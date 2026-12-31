#include "CacheRecordStorage.h"
#include "DerivedDataBuildOutput.h"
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
		FBuildOutputBuilder B("Fixture.Output", 2); B.AddMeta(FValueId::FromName("Metadata"), MakeBuildMetadata(Bytes("meta").GetBytes()));
		B.AddValue(FValueId::FromName("B"), Bytes("small")); B.AddValue(FValueId::FromName("A"), Bytes("large")); B.AddMessage(EBuildMessageSeverity::Warning, "warning"); return std::move(B).Build().value();
	}
}

TEST(FDerivedDataBuildOutputTests, ObservationsStayBoundedAndNeverEnterCacheRecords)
{
	auto Make = [](uint64 Time) {
		FCbWriter Observation; Observation.AddUInt64(Time, "DurationNanoseconds");
		FBuildOutputBuilder Builder("Fixture.Output", 2); Builder.AddValue(FValueId::FromName("Data"), Bytes("same"));
		Builder.AddObservation(FValueId::FromName("Timing"), Observation.SaveObject()); return std::move(Builder).Build().value();
	};
	const auto First = Make(1), Second = Make(2); ASSERT_EQ(First.GetObservations().size(), 1u);
	EXPECT_FALSE(First.CheckLimits({.MaximumObservationBytes = 1})); EXPECT_FALSE(First.CheckLimits({.MaximumObservations = 0}));
	auto A = First.Save(Key()).value(), B = Second.Save(Key()).value();
	EXPECT_TRUE(std::ranges::equal(Durin::DerivedData::Private::EncodeCacheManifest(A)->GetBytes(), Durin::DerivedData::Private::EncodeCacheManifest(B)->GetBytes()));
	EXPECT_TRUE(FBuildOutput::Load(A)->GetObservations().empty());
	FBuildOutputBuilder Limited("Fixture.Output", 2, {.MaximumObservations = 0}); FCbWriter Empty;
	EXPECT_FALSE(Limited.AddObservation(FValueId::FromName("Timing"), Empty.SaveObject()));
}

TEST(FDerivedDataBuildOutputTests, StructuredManifestPreservesLargeTables)
{
	FBuildOutputBuilder Builder("Fixture.Output", 2);
	for (uint32 I = 0; I < 600; ++I) ASSERT_TRUE(Builder.AddValue(FValueId::FromName("Data").MakeIndexed(I), Bytes("same")));
	FCbWriter Metadata; Metadata.AddString("owned", "Name"); ASSERT_TRUE(Builder.AddMeta(FValueId::FromName("Meta"), Metadata.SaveObject()));
	const auto Record = std::move(Builder).Build().value().Save(Key()).value();
	const auto Encoded = Durin::DerivedData::Private::EncodeCacheManifest(Record).value();
	auto Loaded = Durin::DerivedData::Private::DecodeCacheManifest(Key(), Encoded);
	ASSERT_TRUE(Loaded);
	const auto Resolved = Loaded->WithValues(Record.GetValues());
	ASSERT_TRUE(Resolved);
	const auto Output = FBuildOutput::Load(*Resolved);
	ASSERT_TRUE(Output);
	ASSERT_EQ(Output->GetMetadata().size(), 1u);
	EXPECT_TRUE(Output->GetMetadata().front().Object.GetBytes().SharesStorageWith(Encoded));
	ASSERT_EQ(Loaded->GetValues().size(), 600u);
	EXPECT_TRUE(Loaded->GetMeta().GetBytes().SharesStorageWith(Encoded));
	EXPECT_TRUE(std::ranges::equal(Encoded.GetBytes(), Durin::DerivedData::Private::EncodeCacheManifest(*Loaded)->GetBytes()));
}

TEST(FDerivedDataBuildOutputTests, ManifestIgnoresExtensionsButChecksRequiredFieldsAndIdentity)
{
	const auto Record = Output().Save(Key()).value();
	const auto Encoded = Durin::DerivedData::Private::EncodeCacheManifest(Record).value();
	const auto Manifest = FCbObject::TryLoad(Encoded.MakeView(16, Encoded.GetSize() - 32));
	ASSERT_TRUE(Manifest);
	const auto Root = Manifest->GetView();
	const auto Value = Root.Find("Values").AsArrayView().At(0).AsObjectView();
	const auto Attachment = Value.Find("Attachment").AsObjectView();
	enum class ECase { Valid, Version, Algorithm, Namespace, Header, Meta, MissingSize, NullSize, NegativeSize };
	for (auto Case : {ECase::Valid, ECase::Version, ECase::Algorithm, ECase::Namespace, ECase::Header,
		ECase::Meta, ECase::MissingSize, ECase::NullSize, ECase::NegativeSize})
	{
		FCbWriter Changed;
		Changed.AddNull("Extra");
		Changed.AddBinary(Root.Find("Key").AsBinaryView(), "Key");
		if (Case == ECase::Meta) Changed.AddNull("Meta");
		else Changed.AddObject(Root.Find("Meta").AsObjectView(), "Meta");
		Changed.BeginArray("Values");
		Changed.BeginObject();
		Changed.AddObjectId(Value.Find("Id").AsObjectId(), "Id");
		Changed.AddNull("Extra");
		if (Case == ECase::NullSize) Changed.AddNull("RawSize");
		else if (Case == ECase::NegativeSize) Changed.AddInt64(-1, "RawSize");
		else if (Case != ECase::MissingSize) Changed.AddUInt64(Value.Find("RawSize").AsUInt64(), "RawSize");
		Changed.BeginObject("Attachment");
		Changed.AddUInt64(Case == ECase::Version ? 2 : 1, "Version");
		Changed.AddString(Case == ECase::Algorithm ? "sha256" : "xxh3-128", "Algorithm");
		Changed.AddNull("Extra");
		Changed.AddBinary(Attachment.Find("Hash").AsBinaryView(), "Hash");
		Changed.AddString(Case == ECase::Namespace ? "../escape" : "values/v1", "Namespace");
		Changed.EndObject();
		Changed.EndObject();
		Changed.EndArray();
		Changed.AddString(Root.Find("Bucket").AsString(), "Bucket");
		if (Case == ECase::Valid) Changed.AddNull("Kex");
		FByteBuffer WireStorage;
		FMemoryWriter Wire(WireStorage);
		WriteBinaryHeader(Wire, {0x4d424444, Case == ECase::Header ? 2u : 3u, 0});
		const auto Body = Changed.SaveObject();
		Wire.WriteBytes(Body.GetBytes().GetBytes());
		// A later null "Key" must not shadow the original key on input.
		if (Case == ECase::Valid) WireStorage.back() = std::byte{'y'};
		Wire.WriteHash128(FXxHash128::HashBuffer(WireStorage));
		const auto Loaded = Durin::DerivedData::Private::DecodeCacheManifest(Key(), FSharedByteBuffer::Take(std::move(WireStorage)));
		ASSERT_EQ(Loaded.has_value(), Case == ECase::Valid) << int(Case);
		if (Loaded)
		{
			ASSERT_EQ(Loaded->GetValues().size(), 1u);
			EXPECT_EQ(Loaded->GetValues().front().Value.GetRawHash(), Record.GetValues().front().Value.GetRawHash());
		}
	}
}

TEST(FDerivedDataBuildOutputTests, BuildFieldsMayBeReorderedAndExtendedButRequireValidDiagnosticText)
{
	const auto Id = FValueId::FromName("Meta");
	enum class EText { Empty, Missing, InvalidUtf8 };
	for (auto Text : {EText::Empty, EText::Missing, EText::InvalidUtf8})
	{
		FCbWriter Writer;
		Writer.AddUInt64(2, "Version");
		Writer.AddString("Fixture.Output", "Schema");
		Writer.AddNull("Extra");
		Writer.BeginArray("Metadata");
		Writer.BeginObject();
		Writer.BeginObject("Object");
		Writer.EndObject();
		Writer.AddNull("Extra");
		Writer.AddObjectId({Id.GetBytes()}, "Id");
		Writer.EndObject();
		Writer.EndArray();
		Writer.BeginArray("Messages");
		Writer.BeginObject();
		if (Text == EText::Empty) Writer.AddString("", "Text");
		else if (Text == EText::InvalidUtf8) Writer.AddString("\xff", "Text");
		Writer.AddNull("Extra");
		Writer.AddUInt64(0, "Severity");
		Writer.EndObject();
		Writer.EndArray();
		Writer.AddUInt64(1, "BuildOutput");
		FCacheRecordBuilder Record{Key()};
		ASSERT_TRUE(Record.SetMeta(Writer.SaveObject()));
		const auto Loaded = FBuildOutput::Load(std::move(Record).Build().value());
		ASSERT_EQ(Loaded.has_value(), Text == EText::Empty);
		if (Loaded)
		{
			EXPECT_NE(Loaded->FindMeta(Id), nullptr);
			ASSERT_EQ(Loaded->GetMessages().size(), 1u);
			EXPECT_TRUE(Loaded->GetMessages().front().Text.empty());
		}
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

TEST(FDerivedDataBuildOutputTests, InvalidDiagnosticTextFailsCacheConversion)
{
	FBuildOutputBuilder Builder("Fixture.Output", 1);
	ASSERT_TRUE(Builder.AddMessage(EBuildMessageSeverity::Warning, "truncated \xe2\x82"));
	const auto Output = std::move(Builder).Build();
	ASSERT_TRUE(Output);
	const auto Record = Output->Save(Key());
	ASSERT_FALSE(Record);
	EXPECT_EQ(Record.error().Code, ECacheError::InvalidRequest);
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
	ASSERT_TRUE(Builder.AddMessage(EBuildMessageSeverity::Note, ""));
	ASSERT_TRUE(Builder.AddLog("Fixture", EBuildLogSeverity::Warning, "diagnostic"));
	const auto Record = std::move(Builder).Build().value().Save(Key()).value();
	const auto Loaded = FBuildOutput::Load(Record);
	ASSERT_TRUE(Loaded);
	ASSERT_NE(Loaded->FindValue(Id), nullptr);
	EXPECT_FALSE(Loaded->FindValue(Id)->HasData());
	EXPECT_EQ(Loaded->FindValue(Id)->GetRawHash(), Value.GetRawHash());
	ASSERT_EQ(Loaded->GetMessages().size(), 1u);
	EXPECT_EQ(Loaded->GetMessages()[0].Severity, EBuildMessageSeverity::Note);
	EXPECT_TRUE(Loaded->GetMessages()[0].Text.empty());
	ASSERT_EQ(Loaded->GetLogs().size(), 1u);
	EXPECT_EQ(Loaded->GetLogs()[0].Category, "Fixture");
	EXPECT_EQ(Loaded->GetLogs()[0].Text, "diagnostic");
}
