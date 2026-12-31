#include "CacheRecordStorage.h"
#include "DerivedDataBuildOutput.h"
#include "DerivedDataCacheRecordPrivate.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::DerivedData;
	auto Bytes(std::string_view Text) -> FSharedByteBuffer { return FSharedByteBuffer::Copy(std::as_bytes(std::span(Text))); }
	auto Key() -> FCacheKey { return FCacheKey::FromHash(FCacheBucket::FromString("OutputFixtures"), FXxHash128::HashBuffer("action")); }
	auto Output() -> FBuildOutput
	{
		FBuildOutputBuilder B("Fixture.Output", 2); auto Meta = MakeBuildMetadata(Bytes("meta")).value(); B.AddMeta(FValueId::FromName("Metadata"), std::move(Meta));
		B.AddValue(FValueId::FromName("B"), Bytes("small")); B.AddValue(FValueId::FromName("A"), Bytes("large")); B.AddMessage(EBuildMessageSeverity::Warning, "warning"); return std::move(B).Build().value();
	}
}

TEST(FDerivedDataBuildOutputTests, ObservationsStayBoundedAndNeverEnterCacheRecords)
{
	auto Make = [](uint64 Time) {
		FCbWriter Observation; Observation.AddUInt64(Time, "DurationNanoseconds");
		FBuildOutputBuilder Builder("Fixture.Output", 2); Builder.AddValue(FValueId::FromName("Data"), Bytes("same"));
		Builder.AddObservation(FValueId::FromName("Timing"), Observation.SaveObject().value()); return std::move(Builder).Build().value();
	};
	const auto First = Make(1), Second = Make(2); ASSERT_EQ(First.GetObservations().size(), 1u);
	EXPECT_FALSE(First.CheckLimits({.MaximumObservationBytes = 1})); EXPECT_FALSE(First.CheckLimits({.MaximumObservations = 0}));
	auto A = First.Save(Key()).value(), B = Second.Save(Key()).value();
	EXPECT_TRUE(std::ranges::equal(Durin::DerivedData::Private::EncodeCacheManifest(A)->GetBytes(), Durin::DerivedData::Private::EncodeCacheManifest(B)->GetBytes()));
	EXPECT_TRUE(FBuildOutput::Load(A)->GetObservations().empty());
	FBuildOutputBuilder Limited("Fixture.Output", 2, {.MaximumObservations = 0}); FCbWriter Empty;
	EXPECT_FALSE(Limited.AddObservation(FValueId::FromName("Timing"), Empty.SaveObject().value()));
}

TEST(FDerivedDataBuildOutputTests, StructuredManifestPreservesLargeTablesAndRejectsUnknownIdentities)
{
	FBuildOutputBuilder Builder("Fixture.Output", 2);
	for (uint32 I = 0; I < 600; ++I) ASSERT_TRUE(Builder.AddValue(FValueId::FromName("Data").MakeIndexed(I), Bytes("same")));
	FCbWriter Metadata; Metadata.AddString("owned", "Name"); ASSERT_TRUE(Builder.AddMeta(FValueId::FromName("Meta"), Metadata.SaveObject().value()));
	const auto Record = std::move(Builder).Build().value().Save(Key()).value();
	const auto Encoded = Durin::DerivedData::Private::EncodeCacheManifest(Record).value();
	auto Loaded = Durin::DerivedData::Private::DecodeCacheManifest(Key(), Encoded);
	ASSERT_TRUE(Loaded);
	const auto Resolved = Loaded->WithValues(Record.GetValues());
	ASSERT_TRUE(Resolved);
	EXPECT_TRUE(FBuildOutput::Load(*Resolved));
	ASSERT_EQ(Loaded->GetValues().size(), 600u);
	EXPECT_TRUE(Loaded->GetMeta().GetBytes().SharesStorageWith(Encoded));
	EXPECT_TRUE(std::ranges::equal(Encoded.GetBytes(), Durin::DerivedData::Private::EncodeCacheManifest(*Loaded)->GetBytes()));
	constexpr auto Limits = Durin::DerivedData::Private::RecordCbLimits;
	const auto Root = FCbObject::TryLoad(Encoded.MakeView(16, Encoded.GetSize() - 32), Limits).value().GetView();
	ASSERT_EQ(Root.Find("Values").AsArray().Num(), 600u);
	for (uint32 Case = 0; Case < 5; ++Case)
	{
		FCbWriter Values(Limits), Changed(Limits);
		for (const auto& Field : Root.Find("Values").AsArray().GetFields())
		{
			const auto Value = Field.AsObject(); const auto Original = Value.Find("Attachment").AsObject(); FCbWriter Attachment, Descriptor;
			Attachment.AddUInt64(Case == 0 ? 2 : 1, "Version"); Attachment.AddString(Case == 1 ? "sha256" : "xxh3-128", "Algorithm");
			Attachment.AddString(Case == 2 ? "../escape" : "values/v1", "Namespace"); Attachment.AddBinary(*Original.Find("Hash").AsBinary(), "Hash");
			Descriptor.AddObjectId(*Value.Find("Id").AsObjectId(), "Id"); Descriptor.AddUInt64(*Value.Find("RawSize").AsUInt64(), "RawSize");
			Descriptor.AddObject(Attachment.SaveObject().value(), "Attachment"); Values.AddObject(Descriptor.SaveObject().value());
		}
		Changed.AddArray(Values.SaveArray().value(), "Values");
		Changed.AddObject(FCbObject::TryLoad(Root.Find("Meta").GetBytes()).value(), "Meta");
		Changed.AddString(std::string(*Root.Find("Bucket").AsString()), "Bucket"); Changed.AddBinary(*Root.Find("Key").AsBinary(), "Key");
		if (Case == 3) Changed.AddNull("Unknown");
		FByteBuffer WireStorage;
		FMemoryWriter Wire(WireStorage);
		WriteBinaryHeader(Wire, {0x4d424444, Case == 4 ? 2u : 3u, 0});
		Wire.WriteBytes(Changed.SaveObject()->GetBytes().GetBytes());
		Wire.WriteHash128(FXxHash128::HashBuffer(WireStorage));
		EXPECT_FALSE(Durin::DerivedData::Private::DecodeCacheManifest(Key(), FSharedByteBuffer::Take(std::move(WireStorage)))) << Case;
	}
}

TEST(FDerivedDataBuildOutputTests, ValueIdsAreFixedStableAndIndexed)
{
	static_assert(sizeof(FValueId) == 12); const auto A = FValueId::FromName("Stable.Name"); EXPECT_FALSE(A.IsNull()); EXPECT_EQ(A, FValueId::FromName("Stable.Name")); EXPECT_NE(A, FValueId::FromName("Other")); EXPECT_NE(A.MakeIndexed(1), A.MakeIndexed(2)); EXPECT_TRUE(A.MakeIndexed(FValueId::MaximumIndex + 1).IsNull());
}

TEST(FDerivedDataBuildOutputTests, ValueReferencesDistinguishEmptyDataFromAbsentData)
{
	EXPECT_FALSE(FValue{}.HasData());
	for (const auto& Data : {Bytes("value"), FSharedByteBuffer{}})
	{
		const FValue Value(Data);
		ASSERT_TRUE(Value.HasData());
		const auto Reference = Value.RemoveData();
		EXPECT_FALSE(Reference.HasData());
		EXPECT_TRUE(Reference.GetData().IsEmpty());
		EXPECT_EQ(Reference.GetRawHash(), Value.GetRawHash());
		EXPECT_EQ(Reference.GetRawSize(), Value.GetRawSize());
		EXPECT_TRUE(Value.HasData());
	}
}

TEST(FDerivedDataBuildOutputTests, RoundTripRetainsPayloadsMetadataAndMessages)
{
	auto Built = Output();
	const auto Backing = Built.FindValue(FValueId::FromName("A"))->GetData();
	auto Record = Built.Save(Key());
	ASSERT_TRUE(Record);
	Built = {};
	auto Loaded = FBuildOutput::Load(*Record);
	ASSERT_TRUE(Loaded);
	Record = FCacheRecord{};
	EXPECT_TRUE(Loaded->FindValue(FValueId::FromName("A"))->GetData().SharesStorageWith(Backing));
	EXPECT_EQ(GetBuildMetadataPayload(*Loaded).GetSize(), 4u);
	ASSERT_EQ(Loaded->GetMessages().size(), 1u);
	EXPECT_EQ(Loaded->GetMessages()[0].Text, "warning");
}

TEST(FDerivedDataBuildOutputTests, RejectsDuplicatesNullIdsAndLimits)
{
	FBuildOutputBuilder Duplicate("Fixture.Output", 1); const auto Id = FValueId::FromName("Data"); EXPECT_TRUE(Duplicate.AddValue(Id, Bytes("a"))); EXPECT_FALSE(Duplicate.AddValue(Id, Bytes("b")));
	FBuildOutputBuilder Null("Fixture.Output", 1); EXPECT_FALSE(Null.AddValue({}, Bytes("a")));
	FBuildOutputBuilder Limited("Fixture.Output", 1, {.MaximumTotalBytes = 1}); Limited.AddValue(Id, Bytes("too large")); EXPECT_FALSE(std::move(Limited).Build());
	FBuildOutputBuilder NoMessages("Fixture.Output", 1, {.MaximumMessages = 0}); EXPECT_FALSE(NoMessages.AddValue({}, Bytes("a"))); EXPECT_FALSE(std::move(NoMessages).Build());
}

TEST(FDerivedDataBuildOutputTests, SelectiveLoadRetainsDescriptorsAndAppliesOutputBudgets)
{
	const auto Record = Output().Save(Key()).value().RemoveValueData();
	const auto Loaded = FBuildOutput::Load(Record);
	ASSERT_TRUE(Loaded);
	ASSERT_NE(Loaded->FindValue(FValueId::FromName("A")), nullptr);
	EXPECT_FALSE(Loaded->FindValue(FValueId::FromName("A"))->HasData());
	EXPECT_EQ(Loaded->FindValue(FValueId::FromName("A"))->GetRawHash(), Record.FindValue(FValueId::FromName("A"))->GetRawHash());
	EXPECT_FALSE(Loaded->CheckLimits({.MaximumTotalBytes = 1}));
	EXPECT_FALSE(FBuildOutput::Load(Record, {.MaximumMetadataBytes = 1}));
}

TEST(FDerivedDataBuildOutputTests, ProductLimitsApplyAcrossCacheRoundTrip)
{
	// The nested message table also exceeds the standalone CB default of 4096 fields.
	const FBuildOutputLimits Limits{.MaximumMessages = 1500};
	FBuildOutputBuilder Builder("Fixture.Output", 1, Limits);
	for (uint32 Index = 0; Index < Limits.MaximumMessages; ++Index)
		ASSERT_TRUE(Builder.AddMessage(EBuildMessageSeverity::Warning, "message"));
	const auto Record = std::move(Builder).Build().value().Save(Key()).value();
	const auto Encoded = Durin::DerivedData::Private::EncodeCacheManifest(Record);
	ASSERT_TRUE(Encoded);
	const auto Loaded = Durin::DerivedData::Private::DecodeCacheManifest(Key(), *Encoded);
	ASSERT_TRUE(Loaded);
	const auto Default = FBuildOutput::Load(*Loaded);
	ASSERT_FALSE(Default);
	EXPECT_EQ(Default.error().Code, ECacheError::ValueTooLarge);
	const auto Output = FBuildOutput::Load(*Loaded, Limits);
	ASSERT_TRUE(Output);
	EXPECT_EQ(Output->GetMessages().size(), Limits.MaximumMessages);
}

TEST(FDerivedDataBuildOutputTests, ExplicitSavePreservesLogsAndReferences)
{
	const auto Id = FValueId::FromName("Payload");
	const FValue Value(Bytes("resident"));
	FBuildOutputBuilder Builder("Fixture", 1);
	ASSERT_TRUE(Builder.AddValue(Id, Value.RemoveData()));
	ASSERT_TRUE(Builder.AddLog("Fixture", EBuildLogSeverity::Warning, "diagnostic"));
	const auto Record = std::move(Builder).Build().value().Save(Key()).value();
	const auto Loaded = FBuildOutput::Load(Record);
	ASSERT_TRUE(Loaded);
	ASSERT_NE(Loaded->FindValue(Id), nullptr);
	EXPECT_FALSE(Loaded->FindValue(Id)->HasData());
	EXPECT_EQ(Loaded->FindValue(Id)->GetRawHash(), Value.GetRawHash());
	ASSERT_EQ(Loaded->GetLogs().size(), 1u);
	EXPECT_EQ(Loaded->GetLogs()[0].Category, "Fixture");
	EXPECT_EQ(Loaded->GetLogs()[0].Text, "diagnostic");
}
