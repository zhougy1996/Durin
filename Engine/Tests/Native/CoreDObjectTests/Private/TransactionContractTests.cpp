#include "DObject/TransactionObjectReference.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectGlobals.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

TEST(FRuntimeTransactionContractTests, RenameAndOuterChangeRespectLiveSiblingNames)
{
	using namespace Durin;
	auto* First = NewObject<DObject>();
	auto* Second = NewObject<DObject>();
	auto* Target = NewObject<DObject>(First, "Movable");
	auto* Sibling = NewObject<DObject>(First, "Reserved");
	auto* Occupant = NewObject<DObject>(Second, "Movable");
	Target->Rename(Sibling->GetFName());
	EXPECT_EQ(Target->GetFName(), FName("Movable"));
	Target->SetOuterPrivate(Second);
	EXPECT_EQ(Target->GetOuter(), First);
	Occupant->Rename("Released");
	Target->SetOuterPrivate(Second);
	EXPECT_EQ(Target->GetOuter(), Second);
}

TEST(FRuntimeTransactionContractTests, ExactReferencePreservesIdentityAndRejectsGarbageAndSlotReuse)
{
	auto* FirstOuter = Durin::NewObject<Durin::DObject>();
	auto* SecondOuter = Durin::NewObject<Durin::DObject>();
	auto* Object = Durin::NewObject<Durin::DObject>(FirstOuter, Durin::FName("PersistentObject"));
	const Durin::FPersistentObjectRef Reference(Object);
	EXPECT_EQ(Durin::FPersistentObjectRef(), Durin::FPersistentObjectRef(nullptr));
	EXPECT_FALSE(Reference.IsNull());
	EXPECT_FALSE(Reference.IsStale());
	EXPECT_EQ(Reference.Resolve(), Object);

	Object->Rename(Durin::FName("PersistentObjectRenamed"));
	Object->SetOuterPrivate(SecondOuter);
	EXPECT_EQ(Reference.Resolve(), Object);
	Durin::MarkAsGarbage(Object);
	EXPECT_TRUE(Durin::FPersistentObjectRef(Object).IsStale());
	EXPECT_EQ(Reference.Resolve(), nullptr);
	EXPECT_TRUE(Reference.IsStale());
	EXPECT_EQ(Reference.Get(), Object);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Reference.Resolve(), nullptr);
	EXPECT_TRUE(Durin::FPersistentObjectRef(Object).IsNull());

	auto* Reused = Durin::NewObject<Durin::DObject>();
	EXPECT_NE(Durin::FObjectKey(Reused), Reference.GetKey());
	EXPECT_EQ(Reference.Get(), nullptr);
	EXPECT_EQ(Reference.Resolve(), nullptr);
	Durin::MarkAsGarbage(Reused);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
