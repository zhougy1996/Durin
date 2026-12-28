#include <gtest/gtest.h>
#include "Editor/EditorTransactionTestSupport.h"

#include "Actors/CameraActor.h"
#include "Actors/ActorHierarchyCommand.h"
#include "Actors/ActorHierarchyQuery.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transaction.h"
#include "Engine/Level.h"
#include "EditorSupportDelegates.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"

namespace
{
	using namespace Durin;

	struct FAttachmentFixture
	{
		Tests::FActorEditorFixture Editor;
		DLevel* Level = nullptr;

		FAttachmentFixture()
		{
			Level = Editor.GetWorld()->GetCurrentLevel();
		}
	};

	auto ExpectTransformNear(const FTransform& Actual, const FTransform& Expected) -> void
	{
		EXPECT_NEAR(Actual.Translation.x, Expected.Translation.x, 1e-9);
		EXPECT_NEAR(Actual.Translation.y, Expected.Translation.y, 1e-9);
		EXPECT_NEAR(Actual.Translation.z, Expected.Translation.z, 1e-9);
		EXPECT_NEAR(Actual.Scale3D.x, Expected.Scale3D.x, 1e-9);
		EXPECT_NEAR(Actual.Scale3D.y, Expected.Scale3D.y, 1e-9);
		EXPECT_NEAR(Actual.Scale3D.z, Expected.Scale3D.z, 1e-9);
		EXPECT_NEAR(Actual.Rotation.x, Expected.Rotation.x, 1e-9);
		EXPECT_NEAR(Actual.Rotation.y, Expected.Rotation.y, 1e-9);
		EXPECT_NEAR(Actual.Rotation.z, Expected.Rotation.z, 1e-9);
		EXPECT_NEAR(Actual.Rotation.w, Expected.Rotation.w, 1e-9);
	}
}

TEST(FEditorActorAttachmentTests, PreviewAndExecutionReportTheSameHierarchyIssueWithoutHistory)
{
	using EIssue = EActorHierarchyIssue;
	FAttachmentFixture F;
	auto& Level = *F.Level;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Parent = Level.SpawnActor<ACameraActor>("Parent");
	auto* Child = Level.SpawnActor<ACameraActor>("Child");
	auto* Bare = Level.SpawnActor<AActor>("NoRoot");
	ASSERT_TRUE(Parent && Child && Bare);
	ASSERT_TRUE(Child->AttachToActor(Parent));
	const std::array<AActor*, 1> Parents{Parent}, Children{Child}, Missing{Bare};
	const std::array<AActor*, 2> Repeated{Child, Child};
	const auto Outer = Editor->CreateActorFolder(Level, {}, {}, {false});
	const auto Inner = Editor->CreateActorFolder(Level, Outer, {}, {false});
	ASSERT_TRUE(Outer.IsValid() && Inner.IsValid());
	const auto History = F.Editor.GetTransactions()->GetQueueLength();
	auto Reject = [&](const FActorHierarchyCommand& Command, EIssue Issue, bool ReadOnly = false) {
		const auto Preview = Editor->ValidateHierarchyCommand(Level, Command, {ReadOnly});
		const auto Result = Editor->ExecuteHierarchyCommand(Level, Command, {ReadOnly});
		EXPECT_FALSE(Preview.CanApply());
		EXPECT_EQ(Preview.Issue, Issue);
		EXPECT_EQ(Result.Issue, Issue);
		EXPECT_FALSE(Preview.GetText().empty());
		EXPECT_EQ(Preview.GetText(), Result.GetText());
		EXPECT_EQ(F.Editor.GetTransactions()->GetQueueLength(), History);
	};
	Reject(FAttachActors{Parents, Child}, EIssue::TargetBranch);
	Reject(FAttachActors{Parents, Child, EAttachmentTransformRule::KeepWorld, FAttachActors::EMode::ExplicitBatch}, EIssue::AttachmentCycle);
	Reject(FAttachActors{Missing, Parent}, EIssue::MissingRoot);
	Reject(FAttachActors{Children, Parent}, EIssue::AlreadyAttached);
	Reject(FMoveActorFolder{Outer, Inner}, EIssue::FolderCycle);
	Reject(FMoveActorFolder{Inner, {}}, EIssue::FolderNameConflict);
	Reject(FMoveActorFolder{Inner, Outer}, EIssue::SameParent);
	Reject(FMoveActorFolder{Inner, {}}, EIssue::ReadOnly, true);
	Reject(FMoveActorsToFolder{Repeated, Outer}, EIssue::DuplicateActor);
	Reject(FMoveActorsToFolder{{}, Outer}, EIssue::EmptySelection);
	Reject(FMoveActorsToFolder{Children, FGuid::NewGuid()}, EIssue::MissingFolder);
	Reject(FMoveActorsToFolder{Parents, {}}, EIssue::AlreadyInFolder);
	EXPECT_TRUE(Editor->MoveActorFolder(Level, Inner, Outer, {false}));
	EXPECT_TRUE(Editor->MoveActorsToFolder(Level, Parents, {}, EDetachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(F.Editor.GetTransactions()->GetQueueLength(), History);
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
}

TEST(FEditorActorAttachmentTests, CommandRevalidatesFolderAndDistinguishesSameFolderDetach)
{
	FAttachmentFixture F;
	auto& Level = *F.Level;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Parent = Level.SpawnActor<ACameraActor>("Parent");
	auto* Child = Level.SpawnActor<ACameraActor>("Child");
	ASSERT_TRUE(Parent && Child && Child->AttachToActor(Parent));
	const std::array<AActor*, 1> Children{Child};
	const auto Folder = Editor->CreateActorFolder(Level, {}, {}, {false});
	ASSERT_TRUE(Folder.IsValid());
	const FMoveActorsToFolder Move{Children, Folder};
	ASSERT_TRUE(Editor->ValidateHierarchyCommand(Level, Move, {false}).CanApply());
	ASSERT_TRUE(Editor->DeleteActorFolder(Level, Folder, {false}));
	EXPECT_EQ(Editor->ExecuteHierarchyCommand(Level, Move, {false}).Issue, EActorHierarchyIssue::MissingFolder);
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	const FMoveActorsToFolder Detach{Children, {}};
	ASSERT_TRUE(Editor->ValidateHierarchyCommand(Level, Detach, {false}).CanApply());
	ASSERT_TRUE(Editor->ExecuteHierarchyCommand(Level, Detach, {false}).CanApply());
	EXPECT_FALSE(Child->GetAttachParentActor());
	EXPECT_EQ(Editor->ValidateHierarchyCommand(Level, Detach, {false}).Issue, EActorHierarchyIssue::AlreadyInFolder);
	const std::array<AActor*, 1> Parents{Parent};
	auto CountSubtree = [&] {
		size_t Count = 0;
		ActorHierarchy::VisitSubtrees(Level, Parents, [&](AActor&) { ++Count; return true; });
		return Count;
	};
	EXPECT_EQ(CountSubtree(), 1u);
	ASSERT_TRUE(F.Editor.GetTransactions()->Undo());
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	EXPECT_EQ(CountSubtree(), 2u);
	ASSERT_TRUE(F.Editor.GetTransactions()->Redo());
	EXPECT_EQ(CountSubtree(), 1u);
}

TEST(FEditorActorAttachmentTests, MultiActorReparentAndDetachRoundTripAsTransactions)
{
	FAttachmentFixture Fixture;
	auto* OldParent = Fixture.Level->SpawnActor<ACameraActor>("OldParent");
	auto* NewParent = Fixture.Level->SpawnActor<ACameraActor>("NewParent");
	auto* First = Fixture.Level->SpawnActor<ACameraActor>("First");
	auto* Second = Fixture.Level->SpawnActor<ACameraActor>("Second");
	ASSERT_NE(OldParent, nullptr);
	ASSERT_NE(NewParent, nullptr);
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_TRUE(First->AttachToActor(OldParent));

	FTransform FirstTransform;
	FirstTransform.Translation = {2.0, 3.0, 4.0};
	FTransform SecondTransform;
	SecondTransform.Translation = {-5.0, 6.0, 7.0};
	ASSERT_TRUE(First->SetActorTransform(FirstTransform));
	ASSERT_TRUE(Second->SetActorTransform(SecondTransform));

	auto* Transactions = Fixture.Editor.GetTransactions();
	auto* Editor = Fixture.Editor.GetActorEditor();
	std::array<AActor*, 2> Actors{First, Second};
	ASSERT_TRUE(Editor->AttachActors(*Fixture.Level, Actors, NewParent, EAttachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Transactions->GetUndoContext(false).Description, "Attach actors");
	EXPECT_EQ(First->GetAttachParentActor(), NewParent);
	EXPECT_EQ(Second->GetAttachParentActor(), NewParent);
	ExpectTransformNear(First->GetActorTransform(), FirstTransform);
	ExpectTransformNear(Second->GetActorTransform(), SecondTransform);

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->GetAttachParentActor(), OldParent);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
	ExpectTransformNear(First->GetActorTransform(), FirstTransform);
	ExpectTransformNear(Second->GetActorTransform(), SecondTransform);

	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(First->GetAttachParentActor(), NewParent);
	EXPECT_EQ(Second->GetAttachParentActor(), NewParent);

	ASSERT_TRUE(Editor->DetachActors(*Fixture.Level, Actors, EDetachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Transactions->GetUndoContext(false).Description, "Detach actors");
	EXPECT_EQ(First->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->GetAttachParentActor(), NewParent);
	EXPECT_EQ(Second->GetAttachParentActor(), NewParent);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(First->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
}

TEST(FEditorActorAttachmentTests, SelectionDropAttachesRootsAndPreservesNestedAttachments)
{
	FAttachmentFixture Fixture;
	auto& Level = *Fixture.Level;
	auto* Editor = Fixture.Editor.GetActorEditor();
	auto* Destination = Level.SpawnActor<ACameraActor>("Destination");
	auto* Root = Level.SpawnActor<ACameraActor>("SelectedRoot");
	auto* Middle = Level.SpawnActor<ACameraActor>("UnselectedChild");
	auto* Leaf = Level.SpawnActor<ACameraActor>("SelectedGrandchild");
	ASSERT_TRUE(Destination && Root && Middle && Leaf);
	ASSERT_TRUE(Middle->AttachToActor(Root));
	ASSERT_TRUE(Leaf->AttachToActor(Middle));
	FTransform Transform;
	Transform.Translation = {8.0, 3.0, 2.0};
	ASSERT_TRUE(Destination->SetActorTransform(Transform));

	const std::array<AActor*, 2> Actors{Leaf, Root};
	ASSERT_TRUE(Editor->AttachActorSelection(Level, Actors, Destination, EAttachmentTransformRule::SnapToTarget, {false}));
	EXPECT_EQ(Root->GetAttachParentActor(), Destination);
	EXPECT_EQ(Middle->GetAttachParentActor(), Root);
	EXPECT_EQ(Leaf->GetAttachParentActor(), Middle);
	ExpectTransformNear(Root->GetActorTransform(), Transform);

	ASSERT_TRUE(Fixture.Editor.GetTransactions()->Undo());
	EXPECT_EQ(Root->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Middle->GetAttachParentActor(), Root);
	EXPECT_EQ(Leaf->GetAttachParentActor(), Middle);
}

TEST(FEditorActorAttachmentTests, SelectionDropSkipsTheTargetBranchAndMovesIndependentRoots)
{
	FAttachmentFixture Fixture;
	auto& Level = *Fixture.Level;
	auto* Editor = Fixture.Editor.GetActorEditor();
	auto* Ancestor = Level.SpawnActor<ACameraActor>("Ancestor");
	auto* Destination = Level.SpawnActor<ACameraActor>("Destination");
	auto* Child = Level.SpawnActor<ACameraActor>("Child");
	auto* Independent = Level.SpawnActor<ACameraActor>("Independent");
	ASSERT_TRUE(Ancestor && Destination && Child && Independent);
	ASSERT_TRUE(Destination->AttachToActor(Ancestor));
	ASSERT_TRUE(Child->AttachToActor(Destination));

	const std::array<AActor*, 3> Blocked{Ancestor, Destination, Child};
	EXPECT_FALSE(Editor->CanAttachActorSelection(Level, Blocked, Destination, {false}));
	ASSERT_TRUE(Editor->AttachActorSelection(Level, Blocked, Destination, EAttachmentTransformRule::KeepWorld, {false}));
	EXPECT_FALSE(Fixture.Editor.GetTransactions()->CanUndo());
	const std::array<AActor*, 4> Actors{Child, Independent, Ancestor, Destination};
	EXPECT_FALSE(Editor->CanAttachActorSelection(Level, Actors, Destination, {true}));
	EXPECT_TRUE(Editor->CanAttachActorSelection(Level, Actors, Destination, {false}));
	EXPECT_FALSE(Editor->AttachActors(Level, Actors, Destination, EAttachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Independent->GetAttachParentActor(), nullptr);
	ASSERT_TRUE(Editor->AttachActorSelection(Level, Actors, Destination, EAttachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Ancestor->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Destination->GetAttachParentActor(), Ancestor);
	EXPECT_EQ(Child->GetAttachParentActor(), Destination);
	EXPECT_EQ(Independent->GetAttachParentActor(), Destination);
}

TEST(FEditorActorFolderTests, MovesAttachmentSubtreesAndDetachesOnlySelectedRoots)
{
	FAttachmentFixture Fixture;
	auto& Level = *Fixture.Level;
	auto* Editor = Fixture.Editor.GetActorEditor();
	auto* Transactions = Fixture.Editor.GetTransactions();
	auto* Parent = Level.SpawnActor<ACameraActor>("FolderParent");
	auto* Child = Level.SpawnActor<ACameraActor>("FolderChild");
	auto* Grandchild = Level.SpawnActor<ACameraActor>("FolderGrandchild");
	ASSERT_TRUE(Parent && Child && Grandchild);
	ASSERT_TRUE(Child->AttachToActor(Parent));
	ASSERT_TRUE(Grandchild->AttachToActor(Child));
	FTransform ChildTransform;
	ChildTransform.Translation = {4.0, 5.0, 6.0};
	ASSERT_TRUE(Child->SetActorTransform(ChildTransform));
	const auto GrandchildTransform = Grandchild->GetActorTransform();

	const FGuid Folder = Editor->CreateActorFolder(Level, {}, {}, {false});
	ASSERT_TRUE(Folder.IsValid());
	const std::array<AActor*, 2> ParentAndChild{Parent, Child};
	ASSERT_TRUE(Editor->MoveActorsToFolder(Level, ParentAndChild, Folder, EDetachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	EXPECT_EQ(Grandchild->GetAttachParentActor(), Child);
	EXPECT_EQ(Parent->GetFolderId(), Folder);
	EXPECT_EQ(Child->GetFolderId(), Folder);
	EXPECT_EQ(Grandchild->GetFolderId(), Folder);

	const std::array<AActor*, 1> ChildOnly{Child};
	ASSERT_TRUE(Editor->MoveActorsToFolder(Level, ChildOnly, {}, EDetachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Child->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Grandchild->GetAttachParentActor(), Child);
	EXPECT_FALSE(Child->GetFolderId().IsValid());
	EXPECT_FALSE(Grandchild->GetFolderId().IsValid());
	ExpectTransformNear(Child->GetActorTransform(), ChildTransform);
	ExpectTransformNear(Grandchild->GetActorTransform(), GrandchildTransform);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	EXPECT_EQ(Child->GetFolderId(), Folder);
	EXPECT_EQ(Grandchild->GetFolderId(), Folder);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Child->GetAttachParentActor(), nullptr);
	EXPECT_EQ(Grandchild->GetAttachParentActor(), Child);
	EXPECT_FALSE(Child->GetFolderId().IsValid());
	ExpectTransformNear(Child->GetActorTransform(), ChildTransform);

	ASSERT_TRUE(Editor->AttachActors(Level, ChildOnly, Parent, EAttachmentTransformRule::KeepWorld, {false}));
	EXPECT_EQ(Child->GetFolderId(), Folder);
	EXPECT_EQ(Grandchild->GetFolderId(), Folder);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Child->GetAttachParentActor(), nullptr);
	EXPECT_FALSE(Grandchild->GetFolderId().IsValid());
}

TEST(FEditorActorFolderTests, ValidatesFolderMovesAndPromotesContentsOnDelete)
{
	FAttachmentFixture Fixture;
	auto& Level = *Fixture.Level;
	auto* Editor = Fixture.Editor.GetActorEditor();
	auto* Transactions = Fixture.Editor.GetTransactions();
	auto* Actor = Level.SpawnActor<ACameraActor>("FolderMember");
	ASSERT_NE(Actor, nullptr);
	const std::array<AActor*, 1> Selection{Actor};
	const FGuid Folder = Editor->CreateActorFolder(Level, {}, Selection, {false});
	const FGuid Nested = Editor->CreateActorFolder(Level, Folder, {}, {false});
	const FGuid Other = Editor->CreateActorFolder(Level, {}, {}, {false});
	ASSERT_TRUE(Folder.IsValid() && Nested.IsValid() && Other.IsValid());
	EXPECT_FALSE(Editor->CreateActorFolder(Level, {}, {}, {true}).IsValid());
	EXPECT_FALSE(Editor->CanMoveActorFolder(Level, Folder, Nested, {false}));
	EXPECT_FALSE(Editor->CanMoveActorFolder(Level, Folder, Other, {true}));
	EXPECT_FALSE(Editor->MoveActorFolder(Level, Folder, Nested, {false}));
	ASSERT_TRUE(Editor->RenameActorFolder(Level, Folder, "Lighting", {false}));
	EXPECT_FALSE(Editor->RenameActorFolder(Level, Other, "lighting", {false}));
	ASSERT_TRUE(Editor->MoveActorFolder(Level, Folder, Other, {false}));
	EXPECT_EQ(Actor->GetFolderId(), Folder);
	ASSERT_TRUE(Editor->DeleteActorFolder(Level, Folder, {false}));
	EXPECT_EQ(Actor->GetFolderId(), Other);
	const auto& Folders = Level.GetActorFolders();
	ASSERT_EQ(Folders.size(), 2u);
	EXPECT_EQ(Folders.front().Id, Nested);
	EXPECT_EQ(Folders.front().ParentId, Other);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Actor->GetFolderId(), Folder);
	ASSERT_EQ(Level.GetActorFolders().size(), 3u);
	EXPECT_EQ(Level.GetActorFolders()[1].ParentId, Folder);
}

TEST(FEditorActorFolderTests, SavesAndReloadsFoldersAndTheirMembers)
{
	FAttachmentFixture Fixture;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "ActorFolders";
	Testing::RegisterMountPointForTests("/ActorFolders/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ActorFolders/FolderRoundTrip", Path));
	DWorld* Map = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Map));
	ASSERT_TRUE(Fixture.Editor.OpenMap(Map));
	auto* Level = Map->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<ACameraActor>("FolderMember");
	ASSERT_NE(Actor, nullptr);
	auto* Editor = Fixture.Editor.GetActorEditor();
	const std::array<AActor*, 1> Selection{Actor};
	const FGuid Folder = Editor->CreateActorFolder(*Level, {}, Selection, {false});
	const FGuid Empty = Editor->CreateActorFolder(*Level, Folder, {}, {false});
	ASSERT_TRUE(Folder.IsValid() && Empty.IsValid());
	ASSERT_TRUE(Editor->RenameActorFolder(*Level, Folder, "Lighting", {false}));
	ASSERT_TRUE(SavePackage(Level->GetPackage()));
	Fixture.Editor.GetTransactions()->Reset();
	Fixture.Editor.CloseMap();
	ASSERT_TRUE(UnloadPackage(Path));

	auto* LoadedMap = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path), EObjectLoadFlags::NoWarn);
	ASSERT_NE(LoadedMap, nullptr);
	auto* Loaded = LoadedMap->GetPersistentLevel();
	ASSERT_NE(Loaded, nullptr);
	const auto& Folders = Loaded->GetActorFolders();
	ASSERT_EQ(Folders.size(), 2u);
	EXPECT_EQ(Folders[0].Id, Folder);
	EXPECT_EQ(Folders[0].Name, "Lighting");
	EXPECT_EQ(Folders[1].Id, Empty);
	EXPECT_EQ(Folders[1].ParentId, Folder);
	const auto* LoadedActor = Loaded->FindActorByName("FolderMember");
	ASSERT_NE(LoadedActor, nullptr);
	EXPECT_EQ(LoadedActor->GetFolderId(), Folder);
	EXPECT_TRUE(UnloadPackage(Path));
}

TEST(FEditorActorAttachmentTests, CanceledBatchStillChangesAndDirtiesEachChildWithoutUndoHistory)
{
	Tests::FActorEditorFixture Fixture;
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/AttachmentBatch/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/AttachmentBatch/Level", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	ASSERT_TRUE(Package);
	ASSERT_TRUE(Fixture.OpenMap(NewObject<DWorld>(Package.Get(), "Level")));
	auto* Level = Fixture.GetWorld()->GetPersistentLevel();
	auto* Parent = Level->SpawnActor<ACameraActor>("Parent");
	std::array<AActor*, 2> Children{Level->SpawnActor<ACameraActor>("First"), Level->SpawnActor<ACameraActor>("Second")};
	ASSERT_TRUE(Parent && Children[0] && Children[1]);
	auto* Transactions = Fixture.GetTransactions();
	auto* Editor = Fixture.GetActorEditor();
	for (const bool bAttach : {true, false})
	{
		Package->ClearDirty();
		AActor* ExpectedParent = bAttach ? Parent : nullptr;
		int Cancellations = 0;
		const auto Handle = OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
			if (!Transactions->IsActive() || !Package->IsDirty()) return;
			EXPECT_EQ(Children[0]->GetAttachParentActor(), ExpectedParent);
			EXPECT_NE(Children[1]->GetAttachParentActor(), ExpectedParent);
			++Cancellations;
			Transactions->Cancel();
		});
		const bool bChanged = bAttach
			? Editor->AttachActors(*Level, Children, Parent, EAttachmentTransformRule::KeepWorld, {false})
			: Editor->DetachActors(*Level, Children, EDetachmentTransformRule::KeepWorld, {false});
		OnAssetPackagesChanged().Remove(Handle);
		EXPECT_TRUE(bChanged);
		EXPECT_EQ(Cancellations, 1);
		for (auto* Child : Children) EXPECT_EQ(Child->GetAttachParentActor(), ExpectedParent);
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_EQ(Transactions->GetQueueLength(), 0u);
	}
}

TEST(FEditorActorAttachmentTests, SelectedTransformRulesProduceReversibleResults)
{
	FAttachmentFixture Fixture;
	auto* Parent = Fixture.Level->SpawnActor<ACameraActor>("Parent");
	auto* Child = Fixture.Level->SpawnActor<ACameraActor>("Child");
	ASSERT_NE(Parent, nullptr);
	ASSERT_NE(Child, nullptr);
	FTransform ParentTransform;
	ParentTransform.Translation = {10.0, 20.0, 30.0};
	FTransform ChildTransform;
	ChildTransform.Translation = {1.0, 2.0, 3.0};
	ASSERT_TRUE(Parent->SetActorTransform(ParentTransform));
	ASSERT_TRUE(Child->SetActorTransform(ChildTransform));

	auto* Transactions = Fixture.Editor.GetTransactions();
	auto* Editor = Fixture.Editor.GetActorEditor();
	AActor* Target = Child;
	ASSERT_TRUE(Editor->AttachActors(*Fixture.Level, {&Target, 1}, Parent, EAttachmentTransformRule::KeepRelative, {false}));
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	FTransform CombinedTransform = FTransform::Combine(ParentTransform, ChildTransform);
	ExpectTransformNear(Child->GetActorTransform(), CombinedTransform);

	ASSERT_TRUE(Child->DetachFromActor(EDetachmentTransformRule::KeepWorld));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Child->GetAttachParentActor(), nullptr);
	ExpectTransformNear(Child->GetActorTransform(), ChildTransform);

	ASSERT_TRUE(Editor->AttachActors(*Fixture.Level, {&Target, 1}, Parent, EAttachmentTransformRule::SnapToTarget, {false}));
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	ExpectTransformNear(Child->GetActorTransform(), ParentTransform);
	ASSERT_TRUE(Transactions->Undo());

	ASSERT_TRUE(Child->AttachToActor(Parent, EAttachmentTransformRule::KeepRelative));
	CombinedTransform = Child->GetActorTransform();
	ASSERT_TRUE(Editor->DetachActors(*Fixture.Level, {&Target, 1}, EDetachmentTransformRule::KeepRelative, {false}));
	EXPECT_EQ(Child->GetAttachParentActor(), nullptr);
	ExpectTransformNear(Child->GetActorTransform(), ChildTransform);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	ExpectTransformNear(Child->GetActorTransform(), CombinedTransform);
}

TEST(FEditorActorAttachmentTests, SnapToExistingParentStillChangesTransform)
{
	FAttachmentFixture Fixture;
	auto* Parent = Fixture.Level->SpawnActor<ACameraActor>("SnapParent");
	auto* Child = Fixture.Level->SpawnActor<ACameraActor>("SnapChild");
	ASSERT_TRUE(Child->AttachToActor(Parent));
	FTransform Before;
	Before.Translation = {4.0, 5.0, 6.0};
	ASSERT_TRUE(Child->SetActorTransform(Before));
	auto* Transactions = Fixture.Editor.GetTransactions();
	auto* Editor = Fixture.Editor.GetActorEditor();
	AActor* Target = Child;
	EXPECT_FALSE(Editor->CanAttachActorSelection(*Fixture.Level, {&Target, 1}, Parent, {false}));
	EXPECT_TRUE(Editor->ValidateHierarchyCommand(*Fixture.Level,
		FAttachActors{{&Target, 1}, Parent, EAttachmentTransformRule::SnapToTarget}, {false}).CanApply());
	const auto Result = Editor->AttachActors(*Fixture.Level, {&Target, 1}, Parent, EAttachmentTransformRule::SnapToTarget, {false});
	ASSERT_TRUE(Result);
	EXPECT_TRUE(Fixture.Editor.GetTransactions()->CanUndo());
	ExpectTransformNear(Child->GetActorTransform(), Parent->GetActorTransform());
	ASSERT_TRUE(Transactions->Undo());
	ExpectTransformNear(Child->GetActorTransform(), Before);
}

TEST(FEditorActorAttachmentTests, LaterCycleSkipsActorAndOneUndoRestoresEarlierAttachment)
{
	FAttachmentFixture F;
	auto* Old = F.Level->SpawnActor<ACameraActor>("Old");
	auto* Destination = F.Level->SpawnActor<ACameraActor>("Destination");
	auto* First = F.Level->SpawnActor<ACameraActor>("First");
	auto* Second = F.Level->SpawnActor<ACameraActor>("Second");
	ASSERT_TRUE(First->AttachToActor(Old));
	bool Injected = false;
	auto Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda([&](DLevel& Level, Durin::FActorHierarchyChange) {
		if (&Level != F.Level || Injected || First->GetAttachParentActor() != Destination) return;
		Injected = true;
		EXPECT_TRUE(Destination->AttachToActor(Second)); // Block the next forward write.
	});
	std::array<AActor*, 2> Actors{First, Second};
	auto Result = F.Editor.GetActorEditor()->AttachActors(*F.Level, Actors, Destination, EAttachmentTransformRule::KeepWorld, {false});
	FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);
	EXPECT_TRUE(Injected);
	EXPECT_TRUE(Result);
	EXPECT_EQ(First->GetAttachParentActor(), Destination);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
	ASSERT_EQ(F.Editor.GetTransactions()->GetQueueLength(), 1u);
	ASSERT_TRUE(F.Editor.GetTransactions()->Undo());
	EXPECT_EQ(First->GetAttachParentActor(), Old);
	EXPECT_EQ(Second->GetAttachParentActor(), nullptr);
	EXPECT_FALSE(F.Editor.GetTransactions()->CanUndo());
}

TEST(FEditorActorAttachmentTests, SameFolderRepairFollowsOnlyActorRootsAttachedThroughOwnedComponents)
{
	FAttachmentFixture F;
	auto& Level = *F.Level;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Parent = Level.SpawnActor<ACameraActor>("Parent");
	auto* Child = Level.SpawnActor<ACameraActor>("Child");
	auto* Other = Level.SpawnActor<ACameraActor>("Other");
	ASSERT_TRUE(Parent && Child && Other);
	const std::array<AActor*, 1> Roots{Parent};
	const auto Folder = Editor->CreateActorFolder(Level, {}, Roots, {false});
	ASSERT_TRUE(Folder.IsValid());
	auto* Socket = Cast<DSceneComponent>(Parent->AddInstanceComponent(DSceneComponent::StaticClass()));
	auto* Extra = Cast<DSceneComponent>(Other->AddInstanceComponent(DSceneComponent::StaticClass()));
	ASSERT_TRUE(Socket && Extra);
	ASSERT_TRUE(Child->GetRootComponent()->AttachToComponent(Socket));
	ASSERT_TRUE(Extra->AttachToComponent(Socket));
	EXPECT_EQ(ActorHierarchy::GetParent(*Child), Parent);
	EXPECT_EQ(ActorHierarchy::GetEffectiveFolder(Level, *Child), Folder);
	EXPECT_FALSE(ActorHierarchy::GetParent(*Other));
	const FMoveActorsToFolder Move{Roots, Folder};
	ASSERT_TRUE(Editor->ValidateHierarchyCommand(Level, Move, {false}).CanApply());
	ASSERT_TRUE(Editor->ExecuteHierarchyCommand(Level, Move, {false}).CanApply());
	EXPECT_EQ(Child->GetFolderId(), Folder);
	EXPECT_EQ(Child->GetAttachParentActor(), Parent);
	EXPECT_FALSE(Other->GetFolderId().IsValid());
	EXPECT_EQ(Editor->ValidateHierarchyCommand(Level, Move, {false}).Issue, EActorHierarchyIssue::AlreadyInFolder);
	ASSERT_TRUE(F.Editor.GetTransactions()->Undo());
	EXPECT_FALSE(Child->GetFolderId().IsValid());
	ASSERT_TRUE(F.Editor.GetTransactions()->Redo());
	EXPECT_EQ(Child->GetFolderId(), Folder);
}

TEST(FEditorActorAttachmentTests, SharedPathsPreserveSelectionOrderAndVisitOverlappingSubtreesOnce)
{
	FAttachmentFixture F;
	auto& Level = *F.Level;
	auto* Top = Level.SpawnActor<ACameraActor>();
	auto* Independent = Level.SpawnActor<ACameraActor>();
	ASSERT_TRUE(Top && Independent);
	auto* Branch = Top;
	for (int i = 0; i < 32; ++i)
	{
		auto* Next = Level.SpawnActor<ACameraActor>();
		ASSERT_TRUE(Next && Next->AttachToActor(Branch));
		Branch = Next;
	}
	std::vector<AActor*> Selection;
	for (int i = 0; i < 32; ++i)
	{
		auto* Leaf = Level.SpawnActor<ACameraActor>();
		ASSERT_TRUE(Leaf && Leaf->AttachToActor(Branch));
		Selection.push_back(Leaf);
	}
	EXPECT_EQ(ActorHierarchy::SelectionRoots(Selection), Selection);
	Selection.push_back(Independent);
	Selection.push_back(Top);
	EXPECT_EQ(ActorHierarchy::SelectionRoots(Selection), (std::vector<AActor*>{Independent, Top}));
	size_t Count = 0;
	ActorHierarchy::VisitSubtrees(Level, Selection, [&](AActor&) { ++Count; return true; });
	EXPECT_EQ(Count, 66u);
	Count = 0;
	ActorHierarchy::VisitSubtrees(Level, Selection, [&](AActor&) { ++Count; return false; });
	EXPECT_EQ(Count, 1u);
}

TEST(FEditorActorAttachmentTests, FolderMoveNotifiesOnlyChangedAttachmentRoots)
{
	FAttachmentFixture F;
	auto& Level = *F.Level;
	auto* Editor = F.Editor.GetActorEditor();
	auto* Root = Level.SpawnActor<ACameraActor>("Root");
	auto* Child = Level.SpawnActor<ACameraActor>("Child");
	ASSERT_TRUE(Root && Child && Child->AttachToActor(Root));
	const auto Folder = Editor->CreateActorFolder(Level, {}, {}, {false});
	ASSERT_TRUE(Folder.IsValid());
	std::vector<AActor*> Moved;
	const auto Handle = FEditorSupportDelegates::ActorHierarchyChanged.AddLambda(
		[&](DLevel& Changed, FActorHierarchyChange Change) {
			if (&Changed != &Level) return;
			EXPECT_EQ(Change.Type, EActorHierarchyChange::Moved);
			Moved.push_back(Change.Actor);
		});
	const std::array<AActor*, 2> Actors{Child, Root};
	const bool Applied = Editor->MoveActorsToFolder(Level, Actors, Folder, EDetachmentTransformRule::KeepWorld, {false});
	FEditorSupportDelegates::ActorHierarchyChanged.Remove(Handle);
	ASSERT_TRUE(Applied);
	EXPECT_EQ(Moved, std::vector<AActor*>{Root});
	EXPECT_EQ(Child->GetFolderId(), Folder);
}
