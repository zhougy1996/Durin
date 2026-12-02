#include "Editor/TransactionRecordTestSupport.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"

using namespace Durin::Tests::ObjectState;

TEST(FTransactionTemplateTests, PublishedClassDefaultUsesModifyAndSurvivesRecreationAndGC)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Class = DTransactionRecordParticipant::StaticClass();
	const std::array Classes{Class};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Default = const_cast<DTransactionRecordParticipant*>(static_cast<const DTransactionRecordParticipant*>(Class->GetDefaultObject()));
	ASSERT_NE(Default, nullptr);
	Default->ClearFlags(EObjectFlags::Transactional);
	EXPECT_FALSE(CanTransactObject(*Default));
	EXPECT_FALSE(CaptureSerializedObject(*Default));
	Default->SetFlags(EObjectFlags::Transactional);
	auto State = CaptureSerializedObject(*Default);
	ASSERT_TRUE(State);
	const auto TemplateName = Default->GetFName();
	const auto* TemplateOuter = Default->GetOuter();
	State->ObjectInfo.Identity.OriginalName = "ObsoleteTemplateName";
	State->ObjectInfo.Outer = FPersistentObjectRef(GetTransientPackage());
	ASSERT_NO_THROW(LoadSerializedObject(*Default, *State));
	EXPECT_EQ(Default->GetFName(), TemplateName);
	EXPECT_EQ(Default->GetOuter(), TemplateOuter);
	Default->ClearFlags(EObjectFlags::Transactional);
	EXPECT_THROW(LoadSerializedObject(*Default, *State), std::runtime_error);
	Default->SetFlags(EObjectFlags::Transactional);
	const FPersistentObjectRef Logical(Default);
	const auto Exact = FPersistentObjectRef::FromKey(FObjectKey(Default));
	EXPECT_EQ(Logical.GetReferenceType(), FPersistentObjectRef::EReferenceType::SubObject);
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>());
	Owner->Hard = Default;
	const auto Original = Default->Value;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Edit class default", Default});
		ASSERT_TRUE(Default->Modify(false));
		ASSERT_TRUE(Owner->Modify(false));
		Default->Value = 37;
		Owner->Value = 5;
	}
	Default->Rename("RejectedTemplateRename");
	EXPECT_EQ(Logical.Resolve(), Default);
	Private::ReleaseClassDefaultObjectForTests(Class);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Logical.Resolve(), nullptr);
	EXPECT_EQ(Exact.Resolve(), nullptr);
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Replacement = const_cast<DTransactionRecordParticipant*>(static_cast<const DTransactionRecordParticipant*>(Class->GetDefaultObject()));
	ASSERT_NE(Replacement, nullptr);
	EXPECT_EQ(Logical.Resolve(), Replacement);
	EXPECT_EQ(Logical, FPersistentObjectRef(Replacement));
	EXPECT_EQ(Logical.GetHash(), FPersistentObjectRef(Replacement).GetHash());
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, Replacement);
	const auto LiveFlags = EObjectFlags::Public | EObjectFlags::Standalone;
	const auto PreviousFlags = Replacement->GetObjectFlags() & LiveFlags;
	Replacement->SetFlags(LiveFlags);
	Replacement->Value = 81;
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Replacement->Value, Original);
	EXPECT_EQ(Replacement->GetObjectFlags() & LiveFlags, LiveFlags);
	EXPECT_EQ(Owner->Hard.Get(), Replacement);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 81);
	EXPECT_EQ(Owner->Value, 5);
	Buffer->Reset();
	Replacement->Value = Original;
	Replacement->ClearFlags(LiveFlags & ~PreviousFlags);
}

TEST(FTransactionTemplateTests, DefaultSubobjectHistoryResolvesRecreatedGraphWithoutActivation)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Class = AStaticMeshActor::StaticClass();
	const std::array Classes{Class};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Default = const_cast<AStaticMeshActor*>(static_cast<const AStaticMeshActor*>(Class->GetDefaultObject()));
	ASSERT_NE(Default, nullptr);
	auto* Component = Default->GetStaticMeshComponent();
	ASSERT_NE(Component, nullptr);
	EXPECT_TRUE(Component->HasAnyObjectFlags(EObjectFlags::DefaultSubobject));
	EXPECT_FALSE(CanTransactObject(*Component));
	Component->SetFlags(EObjectFlags::Transactional);
	const FPersistentObjectRef Logical(Component);
	const auto Before = Component->GetRelativeTransform();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Edit default subobject", Component});
		ASSERT_TRUE(Component->Modify(false));
		Component->SetRelativeLocation({12.0, 0.0, 0.0});
	}
	Private::ReleaseClassDefaultObjectForTests(Class);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	Default = const_cast<AStaticMeshActor*>(static_cast<const AStaticMeshActor*>(Class->GetDefaultObject()));
	Component = Default->GetStaticMeshComponent();
	Component->SetFlags(EObjectFlags::Transactional);
	EXPECT_EQ(Logical.Resolve(), Component);
	Component->SetRelativeLocation({29.0, 0.0, 0.0});
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Component->GetRelativeLocation(), Before.Translation);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Component->GetRelativeLocation().x, 29.0);
	EXPECT_FALSE(Component->IsRegistered());
	EXPECT_FALSE(Component->HasBegunPlay());
	Buffer->Reset();
	Component->SetRelativeTransform(Before);
	Component->ClearFlags(EObjectFlags::Transactional);
}

TEST(FTransactionTemplateTests, ResurrectionUsesTheOwningClassDefaultSubobject)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Class = AStaticMeshActor::StaticClass();
	const std::array Classes{Class};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Default = static_cast<const AStaticMeshActor*>(Class->GetDefaultObject());
	ASSERT_NE(Default, nullptr);
	auto* Template = Default->GetStaticMeshComponent();
	ASSERT_NE(Template, nullptr);
	TStrongObjectPtr<AStaticMeshActor> Actor(NewObject<AStaticMeshActor>());
	auto* Component = Actor->GetStaticMeshComponent();
	ASSERT_NE(Component, nullptr);
	const auto Original = Template->GetRelativeTransform();
	struct FRestoreTemplate
	{
		DStaticMeshComponent* Component;
		FTransform Transform;
		~FRestoreTemplate() { Component->SetRelativeTransform(Transform); }
	} Restore{Template, Original};
	Template->SetRelativeLocation({37.0, 0.0, 0.0});
	Component->SetRelativeTransform(Template->GetRelativeTransform());
	auto ChangesFromTemplate = [](DObject& Target) -> std::expected<FTransactionObjectChange, std::string> {
		auto Live = DiffUtil::GetDiffableObject(Target);
		if (!Live) return std::unexpected(Live.error());
		FDiffableObject Dead{.ObjectInfo = Live->ObjectInfo};
		Dead.ObjectInfo.bIsPendingKill = true;
		return DiffUtil::GenerateObjectDiff(Dead, *Live);
	};
	auto Owner = ChangesFromTemplate(*Actor); ASSERT_TRUE(Owner) << Owner.error();
	EXPECT_FALSE(std::ranges::contains(Owner->ChangedProperties, FName("RootComponent")));
	auto Same = ChangesFromTemplate(*Component); ASSERT_TRUE(Same) << Same.error();
	EXPECT_FALSE(std::ranges::contains(Same->ChangedProperties, FName("RelativeLocation")));
	Component->SetRelativeTransform(Original);
	auto Changed = ChangesFromTemplate(*Component); ASSERT_TRUE(Changed) << Changed.error();
	EXPECT_TRUE(std::ranges::contains(Changed->ChangedProperties, FName("RelativeLocation")));
}

namespace
{
	class FReinstancedValueCommand final : public Durin::FCommandChange
	{
	public:
		FReinstancedValueCommand(DTransactionRecordParticipant* Object, int32 InBefore, int32 InAfter, bool InSupport = true)
			: Target(Durin::FPersistentObjectRef::FromKey(Durin::FObjectKey(Object))), Before(InBefore), After(InAfter), bSupport(InSupport) {}
		auto HasExpired(const Durin::DObject*) const noexcept -> bool override { return !Target.Resolve(); }
		auto Apply(Durin::DObject* Owner) -> void override { static_cast<DTransactionRecordParticipant*>(Owner)->Value = After; }
		auto Revert(Durin::DObject* Owner) -> void override { static_cast<DTransactionRecordParticipant*>(Owner)->Value = Before; }
		auto ToString() const -> std::string override { return "Reinstanced native value"; }
		auto AddReferencedObjects(Durin::FReferenceCollector& Collector) -> void override
		{
			if (!bSupport) { std::as_const(Target).AddReferencedObjects(Collector); return; }
			Target.AddReferencedObjects(Collector);
		}
		auto GetAllocatedSize() const -> size_t override { return sizeof(*this); }
	private:
		Durin::FPersistentObjectRef Target;
		int32 Before, After;
		bool bSupport;
	};

	class FTransactionReinstancingTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			using namespace Durin;
			InitializeDObjectSystem();
			Testing::RegisterMountPointForTests("/TransactionReinstance/", Testing::GetTestWorkDirectory().generic_string() + "/");
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/TransactionReinstance/History", Path));
			Current = CreatePackage(Path);
			Candidate = CreatePreparedPackage(Path);
			ASSERT_TRUE(Candidate);
			Old = NewObject<DTransactionRecordParticipant>(Current, "Target", EObjectFlags::Public);
			New = NewObject<DTransactionRecordParticipant>(Candidate, "Target", EObjectFlags::Public);
			Buffer = TStrongObjectPtr<DTransBuffer>(NewObject<DTransBuffer>());
			Current->SetFlags(EObjectFlags::Transactional);
			Current->ClearDirty();
			Pair = {Current, Candidate};
		}
		auto TearDown() -> void override
		{
			Buffer.Reset();
			Durin::MarkObjectHierarchyAsGarbage(Current);
			Durin::MarkObjectHierarchyAsGarbage(Candidate);
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Record(int32 Value) -> void
		{
			Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Reinstanced value", Old});
			ASSERT_TRUE(Old->Modify());
			Old->Value = Value;
		}
		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::DPackage* Current = nullptr;
		Durin::DPackage* Candidate = nullptr;
		DTransactionRecordParticipant* Old = nullptr;
		DTransactionRecordParticipant* New = nullptr;
		Durin::TStrongObjectPtr<Durin::DTransBuffer> Buffer;
		Durin::FObjectReplacementPackagePair Pair;
	};
}

TEST(FTransactionTemplateTests, OpaqueCustomParticipantsExpireBeforeRecreatedDefaultsCanBeMutated)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Class = DTransactionRecordParticipant::StaticClass();
	const std::array Classes{Class};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	auto* Default = const_cast<DTransactionRecordParticipant*>(static_cast<const DTransactionRecordParticipant*>(Class->GetDefaultObject()));
	const auto Original = Default->Value;
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Native default command", Default});
		ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, *Default, std::make_unique<FReinstancedValueCommand>(Default, Original, 8, false)));
	}
	Private::ReleaseClassDefaultObjectForTests(Class);
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	Default = const_cast<DTransactionRecordParticipant*>(static_cast<const DTransactionRecordParticipant*>(Class->GetDefaultObject()));
	Default->Value = 93;
	EXPECT_FALSE(Buffer->Undo());
	EXPECT_EQ(Default->Value, 93);
	Buffer->Reset();
	Default->Value = Original;
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_F(FTransactionReinstancingTests, UndoDeletionAfterSameNameOverwriteUsesTheSameRegisteredIdentity)
{
	using namespace Durin;
	ASSERT_TRUE(std::ranges::contains(Current->GetTopLevelAssets(), Old));
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Delete top-level object"});
		ASSERT_TRUE(Old->Modify());
		Old->MarkAsGarbage();
	}
	EXPECT_FALSE(std::ranges::contains(Current->GetTopLevelAssets(), Old));
	const FObjectKey OriginalKey(Old);
	auto* Reconstructed = NewObject<DTransactionRecordParticipant>(Current, "Target", EObjectFlags::Public);
	ASSERT_EQ(Reconstructed, Old);
	EXPECT_EQ(FObjectKey(Reconstructed), OriginalKey);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_FALSE(Old->IsGarbage());
	EXPECT_EQ(Old->GetFName(), FName("Target"));
	EXPECT_EQ(Current->FindTopLevelAsset("Target"), Reconstructed);
	EXPECT_TRUE(std::ranges::contains(Current->GetTopLevelAssets(), Old));
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_FALSE(std::ranges::contains(Current->GetTopLevelAssets(), Old));
}

TEST_F(FTransactionReinstancingTests, RootOnlyReplacementResolvesLogicalTargetsAndHardReferencesAtReplay)
{
	using namespace Durin;
	auto MakeSlot = [](DObject* Root) { return NewObject<DObject>(Root, "Slot", EObjectFlags::DefaultSubobject); };
	auto* Original = NewObject<DTransactionRecordParticipant>(MakeSlot(Old), "Leaf");
	auto* Holder = NewObject<DTransactionRecordParticipant>(Current, "Holder");
	Holder->Hard = Original;
	const FPersistentObjectRef Exact = FPersistentObjectRef::FromKey(FObjectKey(Original));
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Edit logical leaf", Original});
		ASSERT_TRUE(Original->Modify(false));
		ASSERT_TRUE(Holder->Modify(false));
		Original->Value = 11;
		Holder->Hard = nullptr;
	}
	auto* Root = NewObject<DTransactionRecordParticipant>(Current, "ReplacementRoot");
	const FObjectReplacementMap::FEntry Entry{Old, Root};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	OnObjectsReinstanced().Broadcast(Map);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, nullptr);
	auto* Leaf = NewObject<DTransactionRecordParticipant>(MakeSlot(Root), "Leaf");
	Leaf->Value = 72;
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, Leaf);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Holder->Hard.Get(), Leaf);
	EXPECT_EQ(Leaf->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Holder->Hard.Get(), nullptr);
	EXPECT_EQ(Leaf->Value, 72);
	EXPECT_EQ(Original->Value, 11);
	EXPECT_EQ(Exact.Get(), Original);
}

TEST_F(FTransactionReinstancingTests, MissingLogicalTargetFlipsAnEmptyInverseAndReplaysItsPeer)
{
	using namespace Durin;
	auto* OldSlot = NewObject<DObject>(Old, "Slot", EObjectFlags::DefaultSubobject);
	auto* Original = NewObject<DTransactionRecordParticipant>(OldSlot, "Leaf");
	auto* Peer = NewObject<DTransactionRecordParticipant>(Current, "Peer");
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Missing logical leaf"});
		ASSERT_TRUE(Original->Modify(false));
		ASSERT_TRUE(Peer->Modify(false));
		Original->Value = 11;
		Peer->Value = 23;
	}
	auto* Root = NewObject<DTransactionRecordParticipant>(Current, "Root");
	const FObjectReplacementMap::FEntry Entry{Old, Root};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	OnObjectsReinstanced().Broadcast(Map);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Peer->Value, 0);
	EXPECT_EQ(Original->Value, 11);
	auto* Slot = NewObject<DObject>(Root, "Slot", EObjectFlags::DefaultSubobject);
	auto* Leaf = NewObject<DTransactionRecordParticipant>(Slot, "Leaf");
	Leaf->Value = 73;
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Peer->Value, 23);
	EXPECT_EQ(Leaf->Value, 73);
	EXPECT_EQ(Leaf->SerializationLoads, 0);
	Leaf->Value = 91;
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Leaf->Value, 73);
	EXPECT_EQ(Peer->Value, 0);
}

TEST_F(FTransactionReinstancingTests, ExplicitReplacementPreservesRedoIdentityAcrossCollection)
{
	using namespace Durin;
	Record(42);
	const auto Id = Buffer->GetUndoContext().TransactionId;
	ASSERT_TRUE(Buffer->Undo());
	TStrongObjectPtr<DPackage> KeepCandidate(Candidate);
	auto* Reinstanced = NewObject<DTransactionRecordParticipant>(Current, "Replacement", EObjectFlags::Public);
	Old->Rename("TRASH_Target");
	Reinstanced->Rename("Target");
	const FObjectKey OldKey(Old);
	const FObjectReplacementMap::FEntry Entries[]{{Old, Reinstanced}};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(Entries));
	Reinstanced->Value = 77;
	Durin::OnObjectsReinstanced().Broadcast(Map);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoCount(), 1u);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetRedoContext().PrimaryObject, Reinstanced);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Reinstanced->Value, 42);
	EXPECT_EQ(Old->Value, 0);
	MarkAsGarbage(Old);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(GDObjectArray.Resolve(OldKey), nullptr);
	ASSERT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Reinstanced->Value, 77);
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Reinstanced->Value, 42);
}

TEST_F(FTransactionReinstancingTests, TargetReplacementPreservesAdjacentHistoryWithoutSerializing)
{
	using namespace Durin;
	Old->bAnnotationEnabled = true;
	Old->AnnotationReference = Old;
	Record(11);
	const auto FirstId = Buffer->GetUndoContext().TransactionId;
	Record(22);
	const auto MiddleId = Buffer->GetUndoContext().TransactionId;
	Record(33);
	const auto RedoId = Buffer->GetUndoContext().TransactionId;
	ASSERT_TRUE(Buffer->Undo());
	auto* Replacement = NewObject<DTransactionRecordParticipant>(Current, "SchemaReplacement");
	Replacement->Value = Old->Value;
	const FObjectReplacementMap::FEntry Entry{Old, Replacement};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	Durin::OnObjectsReinstanced().Broadcast(Map);
	EXPECT_EQ(Replacement->SerializationSaves, 0);
	EXPECT_EQ(Replacement->SerializationLoads, 0);
	ASSERT_EQ(Buffer->GetQueueLength(), 3u);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const auto* Transaction = Buffer->GetTransaction(Index);
		ASSERT_NE(Transaction, nullptr);
		EXPECT_TRUE(Transaction->ContainsObject(Replacement));
		EXPECT_FALSE(Transaction->ContainsObject(Old));
	}
	EXPECT_EQ(Buffer->GetUndoCount(), 1u);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_EQ(Buffer->GetUndoContext().TransactionId, MiddleId);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Replacement->Value, 11);
	ASSERT_EQ(Buffer->GetUndoContext().TransactionId, FirstId);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Replacement->Value, 0);
	EXPECT_EQ(Old->Value, 22);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 11);
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, MiddleId);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 22);
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 33);
}

TEST_F(FTransactionReinstancingTests, RebindingPreservesHistoryWithDifferentConstructionFlagsInTheOppositeSnapshot)
{
	using namespace Durin;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Change value and construction flags", Old});
		ASSERT_TRUE(Old->Modify(false));
		Old->Value = 7;
		Old->SetFlags(EObjectFlags::Intrinsic);
	}
	Old->ClearFlags(EObjectFlags::Intrinsic);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	auto* Replacement = NewObject<DTransactionRecordParticipant>(Current, "Replacement");
	FObjectReplacementMap Map;
	const FObjectReplacementMap::FEntry Entry{Old, Replacement};
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	Durin::OnObjectsReinstanced().Broadcast(Map);
	EXPECT_EQ(Replacement->SerializationSaves, 0);
	EXPECT_EQ(Replacement->SerializationLoads, 0);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
}

TEST_F(FTransactionReinstancingTests, ExplicitMapRebindsWeakSlotsAndCommandsWithoutValidatingUnmappedPeers)
{
	using namespace Durin;
	TStrongObjectPtr<DTransactionRecordParticipant> Replacement(NewObject<DTransactionRecordParticipant>(Current, "Replacement"));
	TStrongObjectPtr<DTransactionRecordParticipant> Peer(NewObject<DTransactionRecordParticipant>(Current, "Peer"));
	TStrongObjectPtr<DTransactionRecordParticipant> Observer(NewObject<DTransactionRecordParticipant>(Current, "Observer"));
	TStrongObjectPtr<DTransactionRecordParticipant> HardOwner(NewObject<DTransactionRecordParticipant>(Current, "HardOwner"));
	Observer->Weak = Old;
	HardOwner->Hard = Old;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Mixed instance replacement", Old});
		ASSERT_TRUE(Peer->Modify());
		Peer->Value = 15;
		ASSERT_TRUE(Observer->Modify());
		Observer->Weak = nullptr;
		ASSERT_TRUE(HardOwner->Modify());
		HardOwner->Hard = nullptr;
		Old->Value = 12;
		GUndo->StoreUndo(Old, std::make_unique<FReinstancedValueCommand>(Old, 0, 12));
	}
	const auto Id = Buffer->GetUndoContext().TransactionId;
	const auto Saves = Peer->SerializationSaves;
	const auto ObserverSaves = Observer->SerializationSaves;
	const auto ObserverLoads = Observer->SerializationLoads;
	const auto HardSaves = HardOwner->SerializationSaves;
	const auto HardLoads = HardOwner->SerializationLoads;
	Peer->bFailSave = true;
	FObjectReplacementMap Map;
	const FObjectReplacementMap::FEntry Entry{Old, Replacement.Get()};
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	Durin::OnObjectsReinstanced().Broadcast(Map);
	EXPECT_EQ(Peer->SerializationSaves, Saves);
	EXPECT_EQ(Observer->SerializationSaves, ObserverSaves);
	EXPECT_EQ(Observer->SerializationLoads, ObserverLoads);
	EXPECT_EQ(HardOwner->SerializationSaves, HardSaves);
	EXPECT_EQ(HardOwner->SerializationLoads, HardLoads);
	EXPECT_EQ(Peer->Value, 15);
	Peer->bFailSave = false;
	ASSERT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Observer->Weak.Get(), Replacement.Get());
	EXPECT_EQ(HardOwner->Hard.Get(), Replacement.Get());
	EXPECT_EQ(Old->Value, 12);
	EXPECT_EQ(Peer->Value, 0);
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Observer->Weak.Get(), nullptr);
	EXPECT_EQ(HardOwner->Hard.Get(), nullptr);
	EXPECT_EQ(Replacement->Value, 12);
}

TEST_F(FTransactionReinstancingTests, ReinstancingPreservesCursorBarriersNullSlotsAndPackageCheckpoints)
{
	using namespace Durin;
	Record(7);
	const auto Prefix = Buffer->GetUndoContext().TransactionId;
	Buffer->SetUndoBarrier();
	auto* Retained = NewObject<DObject>();
	Old->Hard = Retained;
	Old->Weak = Retained;
	Current->ClearDirty();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Clear references", Old});
		ASSERT_TRUE(Old->Modify());
		Old->Value = 42;
		Old->Hard = nullptr;
		Old->Weak = nullptr;
	}
	const auto Middle = Buffer->GetUndoContext().TransactionId;
	Record(88);
	const auto Suffix = Buffer->GetUndoContext().TransactionId;
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Current->IsDirty());

	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionReinstance/Reinstanced", Path));
	auto* Package = CreatePackage(Path);
	auto* Replacement = NewObject<DTransactionRecordParticipant>(Package, "Target", EObjectFlags::Public);
	Package->SetFlags(EObjectFlags::Transactional);
	Package->MarkDirty();
	Replacement->Value = Old->Value;
	const FObjectReplacementMap::FEntry Entries[]{{Current, Package}, {Old, Replacement}, {Retained, nullptr}};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(Entries));
	const auto OldSaves = Old->SerializationSaves;
	const auto OldLoads = Old->SerializationLoads;
	int Notifications = 0;
	const auto Listener = Buffer->OnUndoBufferChanged().AddLambda([&] { ++Notifications; });
	OnObjectsReinstanced().Broadcast(Map);
	Buffer->OnUndoBufferChanged().Remove(Listener);
	EXPECT_EQ(Notifications, 0);
	EXPECT_EQ(Old->SerializationSaves, OldSaves);
	EXPECT_EQ(Old->SerializationLoads, OldLoads);
	EXPECT_EQ(Replacement->SerializationSaves, 0);
	EXPECT_EQ(Replacement->SerializationLoads, 0);
	ASSERT_EQ(Buffer->GetQueueLength(), 3u);
	EXPECT_EQ(Buffer->FindTransactionIndex(Prefix), 0);
	EXPECT_EQ(Buffer->GetUndoCount(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Middle);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Suffix);
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1);
	EXPECT_TRUE(Package->IsDirty());

	ASSERT_TRUE(Buffer->Undo());
	EXPECT_FALSE(Buffer->CanUndo());
	EXPECT_EQ(Replacement->Value, 7);
	EXPECT_EQ(Replacement->Hard.Get(), Retained);
	EXPECT_EQ(Replacement->Weak.Get(), Retained);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Current->IsDirty());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 42);
	EXPECT_EQ(Replacement->Hard.Get(), nullptr);
	EXPECT_EQ(Replacement->Weak.Get(), nullptr);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_EQ(Buffer->GetRedoContext().TransactionId, Suffix);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Replacement->Value, 88);
	EXPECT_EQ(Old->Value, 42);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Replacement->Value, 42);
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1);
	MarkObjectHierarchyAsGarbage(Package);
}

TEST_F(FTransactionReinstancingTests, ActorAnnotationRebindsTypedSceneCacheInPlace)
{
	using namespace Durin;
	auto* BeforeActor = NewObject<DTransactionConstructionActor>(Current, "Actor");
	auto* AfterActor = NewObject<DTransactionConstructionActor>(Candidate, "Actor");
	ASSERT_TRUE(BeforeActor->RerunConstructionScripts());
	ASSERT_TRUE(AfterActor->RerunConstructionScripts());
	auto* BeforeRoot = static_cast<DSceneComponent*>(BeforeActor->FindGeneratedComponent(DTransactionConstructionActor::Key(0)));
	auto* AfterRoot = static_cast<DSceneComponent*>(AfterActor->FindGeneratedComponent(DTransactionConstructionActor::Key(0)));
	static_cast<DTransactionLifecycleScene*>(BeforeRoot)->bUnsupportedInstanceData = true;
	BeforeRoot->SetRelativeLocation({17.0, 0.0, 0.0});
	std::shared_ptr<ITransactionObjectAnnotation> Source = std::make_shared<FActorTransactionAnnotation>(*BeforeActor);
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.Build(std::span(&Pair, 1)));
	FReinstancingReferenceCollector Collector(Map);
	Source->AddReferencedObjects(Collector);
	EXPECT_EQ(AfterRoot->GetRelativeLocation().x, 0.0);
	const auto* Annotation = dynamic_cast<const FActorTransactionAnnotation*>(Source.get());
	ASSERT_NE(Annotation, nullptr);
	const auto& Cache = Annotation->GetComponentInstanceDataCache();
	ASSERT_TRUE(Cache.Validate(AfterActor));
	Cache.ApplyToActor(*AfterActor);
	EXPECT_EQ(AfterRoot->GetRelativeLocation().x, 17.0);
	EXPECT_TRUE(Annotation->GetRootReconstructionData().Validate(AfterActor));
	EXPECT_TRUE(Source->CreateSnapshot(*AfterActor));
	EXPECT_THROW(Annotation->CreateSnapshot(*BeforeActor), std::runtime_error);
}

TEST_F(FTransactionReinstancingTests, GeneratedSourceRejectsSameNamedAuthoredComponentAndPreservesCache)
{
	using namespace Durin;
	auto* BeforeActor = NewObject<DTransactionConstructionActor>(Current, "Actor");
	auto* AfterActor = NewObject<DTransactionConstructionActor>(Candidate, "Actor");
	ASSERT_TRUE(BeforeActor->RerunConstructionScripts());
	auto* BeforeScene = static_cast<DSceneComponent*>(BeforeActor->FindGeneratedComponent(DTransactionConstructionActor::Key(0)));
	BeforeScene->SetRelativeLocation({17.0, 0.0, 0.0});
	FComponentInstanceDataCache Cache(*BeforeActor);
	FActorTransactionAnnotation Annotation(*BeforeActor);
	auto* Impostor = AfterActor->AddInstanceComponent(DTransactionLifecycleScene::StaticClass(), BeforeScene->GetFName());
	ASSERT_NE(Impostor, nullptr);
	FObjectReplacementMap Map; ASSERT_TRUE(Map.Build(std::span(&Pair, 1)));
	FReinstancingReferenceCollector Collector(Map);
	Annotation.AddReferencedObjects(Collector);
	auto* Authored = static_cast<DSceneComponent*>(Impostor);
	Authored->SetRelativeLocation({91.0, 0.0, 0.0});
	Annotation.GetComponentInstanceDataCache().ApplyToActor(*AfterActor);
	EXPECT_EQ(Authored->GetRelativeLocation().x, 91.0);
	EXPECT_FALSE(Cache.FindAndReplaceInstances(Map));
	EXPECT_TRUE(Cache.Validate(BeforeActor));
	EXPECT_FALSE(Cache.Validate(AfterActor));
}

TEST_F(FTransactionReinstancingTests, DerivedInstanceDataWithoutTypedCopyRejectsWithoutSlicingOrChangingSource)
{
	using namespace Durin;
	auto* BeforeActor = NewObject<DTransactionConstructionActor>(Current, "Actor");
	auto* AfterActor = NewObject<DTransactionConstructionActor>(Candidate, "Actor");
	ASSERT_TRUE(BeforeActor->RerunConstructionScripts());
	ASSERT_TRUE(AfterActor->RerunConstructionScripts());
	auto* Component = static_cast<DTransactionLifecycleScene*>(BeforeActor->FindGeneratedComponent(DTransactionConstructionActor::Key(0)));
	Component->bUnsupportedInstanceData = true;
	FComponentInstanceDataCache Cache(*BeforeActor);
	FObjectReplacementMap Map; ASSERT_TRUE(Map.Build(std::span(&Pair, 1)));
	EXPECT_FALSE(Cache.FindAndReplaceInstances(Map));
	EXPECT_TRUE(Cache.Validate(BeforeActor));
	EXPECT_FALSE(Cache.Validate(AfterActor));
}

TEST_F(FTransactionReinstancingTests, ComponentCacheRejectsAssignableButDifferentExactClass)
{
	using namespace Durin;
	auto* BeforeActor = NewObject<AActor>(Current, "Actor");
	auto* AfterActor = NewObject<AActor>(Candidate, "Actor");
	const auto Key = DTransactionConstructionActor::Key(0);
	auto* Scene = static_cast<DSceneComponent*>(BeforeActor->AddComponentByClass(DSceneComponent::StaticClass(), false, FTransform(), false, Key, "Generated"));
	Scene->SetRelativeLocation({17.0, 0.0, 0.0});
	FComponentInstanceDataCache Cache(*BeforeActor);
	ASSERT_NE(AfterActor->AddComponentByClass(DTransactionLifecycleScene::StaticClass(), false, FTransform(), false, Key, "Generated"), nullptr);
	FObjectReplacementMap Map; ASSERT_TRUE(Map.Build(std::span(&Pair, 1)));
	EXPECT_FALSE(Cache.FindAndReplaceInstances(Map));
	EXPECT_TRUE(Cache.Validate(BeforeActor));
}
