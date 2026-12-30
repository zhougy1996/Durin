#include "Serialization/Archive.h"
#include "Serialization/MemoryArchive.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Serialization/StructuredArchive.h"

#include <gtest/gtest.h>

namespace
{
	struct FArchiveFixtureValue
	{
		uint32 Count = 0;
		std::string Label;

		auto Serialize(Durin::FArchive& Ar) -> void
		{
			Ar << Count;
			Durin::SerializeBoundedString(Ar, Label, 32);
		}

		auto operator==(const FArchiveFixtureValue&) const -> bool = default;
	};
}

namespace ArchiveCustomizationTest
{
	struct FFreeValue { uint16 Value = 0; };
	inline auto Serialize(Durin::FArchive& Ar, FFreeValue& Value) -> void { Ar << Value.Value; }
}

TEST(FArchiveTests, ErrorStateStopsWritesAndCriticalEscalationPreservesFirstFailure)
{
	using namespace Durin;
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes);
	EXPECT_FALSE(Writer.IsError());
	EXPECT_FALSE(Writer.IsCriticalError());
	Writer.Fail(EArchiveFailureCode::UnsupportedVersion, "unsupported input version");
	ASSERT_TRUE(Writer.IsError());
	EXPECT_FALSE(Writer.IsCriticalError());
	const auto* FirstFailure = Writer.GetFailure();
	Writer.SetError();
	Writer.SetCriticalError();
	Writer.SetError("later error");
	EXPECT_TRUE(Writer.IsError());
	EXPECT_TRUE(Writer.IsCriticalError());
	EXPECT_EQ(Writer.GetFailure(), FirstFailure);
	EXPECT_EQ(Writer.GetFailure()->Code, EArchiveFailureCode::UnsupportedVersion);
	EXPECT_EQ(Writer.GetFailure()->Message, "unsupported input version");
	uint32 Value = 42;
	Writer << Value;
	EXPECT_TRUE(Bytes.empty());
}

TEST(FArchiveTests, ParameterlessErrorSettersRejectFurtherReads)
{
	using namespace Durin;
	const std::array<std::byte, 1> Bytes{std::byte{7}};
	FMemoryReader Ordinary(Bytes);
	Ordinary.SetError();
	EXPECT_TRUE(Ordinary.IsError());
	EXPECT_FALSE(Ordinary.IsCriticalError());
	uint8 Value = 42;
	Ordinary << Value;
	EXPECT_EQ(Value, 42);
	EXPECT_EQ(Ordinary.Tell(), 0);
	FMemoryReader Critical(Bytes);
	Critical.SetCriticalError();
	EXPECT_TRUE(Critical.IsError());
	EXPECT_TRUE(Critical.IsCriticalError());
	ASSERT_NE(Critical.GetFailure(), nullptr);
	Critical << Value;
	EXPECT_EQ(Value, 42);
	EXPECT_EQ(Critical.Tell(), 0);
}

TEST(FArchiveTests, FormatsFailuresAfterOperationAndTargetCodesWereAdded)
{
	using namespace Durin;
	const std::pair<EArchiveFailureCode, std::string_view> Cases[] = {
		{EArchiveFailureCode::UnsupportedOperation, "UnsupportedOperation"},
		{EArchiveFailureCode::TruncatedPayload, "TruncatedPayload"},
		{EArchiveFailureCode::TrailingData, "TrailingData"},
		{EArchiveFailureCode::UnsupportedTarget, "UnsupportedTarget"}};
	for (const auto& [Code, Name] : Cases)
	{
		FByteBuffer Bytes;
		FMemoryReader Reader(Bytes);
		Reader.Fail(Code, "decode rejected");
		EXPECT_EQ(Reader.GetError(), std::format("ArchiveFailure:{}:: decode rejected", Name));
	}
}

TEST(FArchiveTests, WritesCanonicalLittleEndianPrimitivesAndRoundTrips)
{
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes, Durin::EArchivePurpose::DerivedDataPayload);
	uint16 U16 = 0x1234;
	int32 I32 = -2;
	float Float = 1.0f;
	bool Boolean = true;
	Writer << U16 << I32 << Float << Boolean;
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	EXPECT_EQ(Bytes, (Durin::FByteBuffer{
		std::byte{0x34}, std::byte{0x12}, std::byte{0xfe}, std::byte{0xff},
		std::byte{0xff}, std::byte{0xff}, std::byte{0x00}, std::byte{0x00},
		std::byte{0x80}, std::byte{0x3f}, std::byte{0x01}}));

	uint16 LoadedU16 = 0;
	int32 LoadedI32 = 0;
	float LoadedFloat = 0;
	bool LoadedBoolean = false;
	Durin::FMemoryReader Reader(Bytes, Durin::EArchivePurpose::DerivedDataPayload);
	Reader << LoadedU16 << LoadedI32 << LoadedFloat << LoadedBoolean;
	EXPECT_TRUE(Durin::RequireArchiveEnd(Reader));
	EXPECT_EQ(LoadedU16, U16);
	EXPECT_EQ(LoadedI32, I32);
	EXPECT_EQ(LoadedFloat, Float);
	EXPECT_EQ(LoadedBoolean, Boolean);
}

TEST(FStructuredArchiveTests, BinaryRecordsMatchCanonicalValuesInBothDirections)
{
	using namespace Durin;
	FName Name("Point_7");
	FGuid Guid{1, 2, 3, 4};
	std::string Label("test");
	FByteBuffer Payload{std::byte{0xa5}};
	uint64 Count = 2;
	bool Present = true, Absent = false;
	int32 First = -42, Second = 71;
	FByteBuffer Expected;
	FMemoryWriter Canonical(Expected);
	Canonical << Name << Guid << Absent << Present << Label << Count << First << Second;
	SerializeByteBuffer(Canonical, Payload, 8);
	ASSERT_FALSE(Canonical.IsError());

	auto Transfer = [&](FArchive& Ar) {
		FBinaryArchiveFormatter Formatter(Ar);
		FStructuredArchive Archive(Formatter);
		auto Root = Archive.Open().EnterRecord();
		Root.EnterField("Name") << Name;
		Root.EnterField("Guid") << Guid;
		if (auto Missing = Root.TryEnterField("Skipped", false)) ADD_FAILURE();
		if (auto Text = Root.TryEnterField("Label", Ar.IsSaving())) Text.SerializeString(Label, 4);
		{
			auto Items = Root.EnterField("Items").EnterArray(Count, 2);
			ASSERT_EQ(Count, 2u);
			for (auto* Number : {&First, &Second})
			{
				auto Item = Items.EnterElement().EnterRecord();
				Item.EnterField("Value") << *Number;
			}
		}
		Root.EnterField("Payload").SerializeBytes(Payload, 8);
	};
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes);
	Transfer(Writer);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	EXPECT_EQ(Bytes, Expected);

	Name = FName{};
	Guid = {};
	Count = 0;
	First = Second = 0;
	Label.clear();
	Payload.clear();
	FMemoryReader Reader(Expected);
	Transfer(Reader);
	ASSERT_TRUE(RequireArchiveEnd(Reader)) << Reader.GetError();
	EXPECT_EQ(Name, FName("Point_7"));
	EXPECT_EQ(Guid, (FGuid{1, 2, 3, 4}));
	EXPECT_EQ(Label, "test");
	EXPECT_EQ(First, -42);
	EXPECT_EQ(Second, 71);
	EXPECT_EQ(Payload, FByteBuffer{std::byte{0xa5}});
}

TEST(FStructuredArchiveTests, EmptyValuesAndBoundedReads)
{
	using namespace Durin;
	auto Transfer = [](FArchive& Ar, uint64& Count, std::string& Text, FByteBuffer& Data) {
		FBinaryArchiveFormatter Formatter(Ar);
		FStructuredArchive Archive(Formatter);
		auto Root = Archive.Open().EnterRecord();
		{ auto Empty = Root.EnterField("Empty").EnterArray(Count, 0); }
		Root.EnterField("Text").SerializeString(Text, 4);
		Root.EnterField("Bytes").SerializeBytes(Data, 4);
	};
	FByteBuffer Bytes, Data;
	std::string Text;
	uint64 Count = 0;
	FMemoryWriter Writer(Bytes);
	Transfer(Writer, Count, Text, Data);
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes, FByteBuffer(3 * sizeof(uint64)));
	Count = 17;
	Text = "old";
	Data = {std::byte{1}};
	FMemoryReader Reader(Bytes);
	Transfer(Reader, Count, Text, Data);
	ASSERT_TRUE(RequireArchiveEnd(Reader));
	EXPECT_EQ(Count, 0u);
	EXPECT_TRUE(Text.empty());
	EXPECT_TRUE(Data.empty());

	Bytes[0] = std::byte{1};
	FMemoryReader Invalid(Bytes);
	Text = "keep";
	Transfer(Invalid, Count, Text, Data);
	ASSERT_TRUE(Invalid.IsError());
	EXPECT_EQ(Invalid.GetFailure()->Code, EArchiveFailureCode::LimitExceeded);
	EXPECT_EQ(Count, 0u);
	EXPECT_EQ(Text, "keep");

	Bytes[0] = std::byte{0};
	Bytes[2 * sizeof(uint64)] = std::byte{2};
	Data = {std::byte{7}};
	FMemoryReader Truncated(Bytes);
	Transfer(Truncated, Count, Text, Data);
	ASSERT_TRUE(Truncated.IsCriticalError());
	EXPECT_EQ(Truncated.GetFailure()->Code, EArchiveFailureCode::TruncatedPayload);
	EXPECT_EQ(Data, FByteBuffer{std::byte{7}});
}

TEST(FStructuredArchiveTests, FixedArraysKeepTheirDeclaredExtentWithoutACountPrefix)
{
	using namespace Durin;
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes);
	FBinaryArchiveFormatter Formatter(Writer);
	FStructuredArchive Archive(Formatter);
	{
		auto Root = Archive.Open().EnterRecord();
		{
			auto Items = Root.EnterField("Fixed").EnterFixedArray(2);
			for (uint8 Byte : {uint8{17}, uint8{29}}) Items.EnterElement() << Byte;
		}
		uint8 Tail = 41;
		Root.EnterField("Tail") << Tail;
	}
	ASSERT_FALSE(Writer.IsError());
	EXPECT_EQ(Bytes, (FByteBuffer{std::byte{17}, std::byte{29}, std::byte{41}}));
}

TEST(FStructuredArchiveTests, RejectsInvalidSlotUseAndIncompleteArrays)
{
	using namespace Durin;
	auto Reject = [](auto Write, EArchiveFailureCode Code) {
		FByteBuffer Bytes;
		FMemoryWriter Writer(Bytes);
		FBinaryArchiveFormatter Formatter(Writer);
		FStructuredArchive Archive(Formatter);
		Write(Archive.Open());
		ASSERT_TRUE(Writer.IsError());
		EXPECT_EQ(Writer.GetFailure()->Code, Code);
	};
	Reject([](auto Slot) {
		auto Items = Slot.EnterFixedArray(2);
		uint8 Value = 17;
		Items.EnterElement() << Value;
	}, EArchiveFailureCode::MalformedSerializer);
	Reject([](auto Slot) { uint32 Value = 1; Slot << Value; Slot << Value; }, EArchiveFailureCode::UnbalancedScope);
	Reject([](auto Slot) {
		auto Record = Slot.EnterRecord();
		auto First = Record.EnterField("First");
		int32 Value = 0;
		Record.EnterField("Next") << Value;
	}, EArchiveFailureCode::UnbalancedScope);
	Reject([](auto Slot) {
		uint64 Count = 1;
		auto Items = Slot.EnterArray(Count, 1);
	}, EArchiveFailureCode::MalformedSerializer);
	Reject([](auto Slot) {
		uint64 Count = 0;
		auto Items = Slot.EnterArray(Count, 1);
		Items.EnterElement() << Count;
	}, EArchiveFailureCode::MalformedSerializer);
	Reject([](auto Slot) {
		uint64 Count = 2;
		auto Items = Slot.EnterArray(Count, 1);
	}, EArchiveFailureCode::LimitExceeded);
}

TEST(FArchiveTests, SpanRegionsBoundsAndFailureAreTransactionalAndSticky)
{
	const std::array<std::byte, 5> Bytes{
		std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
	Durin::FMemoryReader Reader(Bytes, Durin::EArchivePurpose::CookedPayload);
	Durin::FByteView Region;
	ASSERT_TRUE(Reader.ReadRegion(3, Region));
	EXPECT_TRUE(std::ranges::equal(Region, std::span(Bytes).first(3)));
	EXPECT_FALSE(Reader.ReadRegion(3, Region));
	ASSERT_NE(Reader.GetFailure(), nullptr);
	EXPECT_EQ(Reader.GetFailure()->Code, Durin::EArchiveFailureCode::TruncatedPayload);
	EXPECT_TRUE(Reader.IsError());
	EXPECT_TRUE(Reader.IsCriticalError());
	EXPECT_EQ(Reader.Tell(), 3);
	uint8 Unchanged = 42;
	Reader << Unchanged;
	EXPECT_EQ(Unchanged, 42);
}

TEST(FArchiveTests, BoundedValuesAlignmentAndTrailingBytesRejectHostileInput)
{
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes, Durin::EArchivePurpose::CookedPayload);
	std::string Label = "abc";
	Durin::SerializeBoundedString(Writer, Label, 3);
	Durin::SerializeAlignment(Writer, 8);
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	ASSERT_EQ(Bytes.size(), 16);

	Bytes.back() = std::byte{1};
	std::string Preserved = "old";
	Durin::FMemoryReader Reader(Bytes, Durin::EArchivePurpose::CookedPayload);
	Durin::SerializeBoundedString(Reader, Preserved, 3);
	EXPECT_EQ(Preserved, "abc");
	Durin::SerializeAlignment(Reader, 8);
	ASSERT_NE(Reader.GetFailure(), nullptr);
	EXPECT_EQ(Reader.GetFailure()->Code, Durin::EArchiveFailureCode::NonZeroPadding);

	const std::array<std::byte, 8> OversizedLength{
		std::byte{4}, std::byte{0}, std::byte{0}, std::byte{0},
		std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}};
	Durin::FMemoryReader BoundedReader(OversizedLength);
	Preserved = "old";
	Durin::SerializeBoundedString(BoundedReader, Preserved, 3);
	EXPECT_EQ(Preserved, "old");
	EXPECT_EQ(BoundedReader.GetFailure()->Code, Durin::EArchiveFailureCode::LimitExceeded);
}

TEST(FArchiveTests, CountingAndHashingArchivesMatchCanonicalMemory)
{
	FArchiveFixtureValue Expected{17, "archive"};
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes, Durin::EArchivePurpose::DerivedDataKey);
	Writer << Expected;

	FArchiveFixtureValue Counted = Expected;
	Durin::FCountingArchive Counter(Durin::EArchivePurpose::DerivedDataKey);
	Counter << Counted;
	EXPECT_EQ(Counter.Tell(), Bytes.size());

	FArchiveFixtureValue Hashed = Expected;
	Durin::FHashingArchive Hash(Durin::EArchivePurpose::DerivedDataKey);
	Hash << Hashed;
	EXPECT_EQ(Hash.Tell(), Bytes.size());
	EXPECT_EQ(Hash.Finalize(), Durin::FXxHash128::HashBuffer(Bytes));
}

TEST(FArchiveTests, MemberAndFreeSerializeCustomizationsShareOneProtocol)
{
	FArchiveFixtureValue Member{9, "member"};
	ArchiveCustomizationTest::FFreeValue Free{0x1234};
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes, Durin::EArchivePurpose::DerivedDataPayload);
	Writer << Member << Free;
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();

	FArchiveFixtureValue LoadedMember;
	ArchiveCustomizationTest::FFreeValue LoadedFree;
	Durin::FMemoryReader Reader(Bytes, Durin::EArchivePurpose::DerivedDataPayload);
	Reader << LoadedMember << LoadedFree;
	EXPECT_TRUE(Durin::RequireArchiveEnd(Reader));
	EXPECT_EQ(LoadedMember, Member);
	EXPECT_EQ(LoadedFree.Value, Free.Value);
}

TEST(FArchiveTests, ContextAndVersionsRemainOrthogonal)
{
	Durin::FArchiveState State;
	State.bFilterEditorOnly = true;
	State.BulkDataPolicy = Durin::EArchiveBulkDataPolicy::External;
	State.Target = {.Platform = "Win64", .Profile = "Shipping"};
	Durin::FArchiveVersionContext Versions{
		.Formats = {{Durin::FName("TXPL"), 3}},
		.CustomVersions = {{{1, 2, 3, 4}, 7}}};
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(
		Bytes, Durin::EArchivePurpose::CookedPayload, State, Versions);
	EXPECT_TRUE(Writer.IsSaving());
	EXPECT_TRUE(Writer.IsPersistent());
	EXPECT_TRUE(Writer.IsCooking());
	EXPECT_TRUE(Writer.IsFilterEditorOnly());
	EXPECT_EQ(Writer.GetBulkDataPolicy(), Durin::EArchiveBulkDataPolicy::External);
	EXPECT_EQ(Writer.GetTarget().Platform, "Win64");
	ASSERT_NE(Writer.GetVersionContext().FindFormat(Durin::FName("TXPL")), nullptr);
	EXPECT_EQ(Writer.GetVersionContext().FindFormat(Durin::FName("TXPL"))->Version, 3);
}

TEST(FArchiveTests, SharedByteBuffersShareImmutableStorageAndReplaceByCandidate)
{
	const std::array<std::byte, 3> Source{std::byte{1}, std::byte{2}, std::byte{3}};
	const Durin::FSharedByteBuffer First = Durin::FSharedByteBuffer::Copy(Source);
	const Durin::FSharedByteBuffer Shared = First;
	const Durin::FSharedByteBuffer Replacement = Durin::FSharedByteBuffer::Copy(
		Durin::FByteView(Source).first(2));

	EXPECT_TRUE(First.SharesStorageWith(Shared));
	EXPECT_FALSE(First.SharesStorageWith(Replacement));
	EXPECT_TRUE(std::ranges::equal(First.GetBytes(), Source));
}

TEST(FArchiveTests, BulkDataInlineRoundTripsAndRejectsCorruptionTransactionally)
{
	const std::array<std::byte, 4> Payload{
		std::byte{0x11}, std::byte{0x22}, std::byte{0x33}, std::byte{0x44}};
	Durin::FArchiveBulkDataValue Source{
		.PayloadId = {1, 2, 3, 4},
		.LogicalSize = Payload.size(),
		.StoredSize = Payload.size(),
		.ContentHash = Durin::FXxHash128::HashBuffer(Payload),
		.Buffer = Durin::FSharedByteBuffer::Copy(Payload)};

	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Writer(Bytes, Durin::EArchivePurpose::BulkData);
	Writer.SerializeBulkData(Source, {});
	ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
	ASSERT_GE(Bytes.size(), 37u);
	EXPECT_TRUE(std::ranges::all_of(
		std::span(Bytes).subspan(17, 20), [](std::byte Byte) { return Byte == std::byte{0}; }));

	Durin::FArchiveBulkDataValue Loaded;
	Durin::FMemoryReader Reader(Bytes, Durin::EArchivePurpose::BulkData);
	Reader.SerializeBulkData(Loaded, {});
	ASSERT_TRUE(Durin::RequireArchiveEnd(Reader)) << Reader.GetError();
	EXPECT_EQ(Loaded.PayloadId, Source.PayloadId);
	EXPECT_EQ(Loaded.ContentHash, Source.ContentHash);
	EXPECT_TRUE(Loaded.ContainerHash.IsZero());
	EXPECT_TRUE(std::ranges::equal(Loaded.Buffer.GetBytes(), Payload));

	auto HistoricalSlots = Bytes;
	HistoricalSlots[17] = std::byte{1};
	HistoricalSlots[33] = std::byte{1};
	Durin::FArchiveBulkDataValue Historical;
	Durin::FMemoryReader HistoricalReader(
		HistoricalSlots, Durin::EArchivePurpose::BulkData);
	HistoricalReader.SerializeBulkData(Historical, {});
	ASSERT_TRUE(Durin::RequireArchiveEnd(HistoricalReader)) << HistoricalReader.GetError();
	EXPECT_EQ(Historical.PayloadId, Source.PayloadId);
	EXPECT_TRUE(std::ranges::equal(Historical.Buffer.GetBytes(), Payload));

	Bytes.back() ^= std::byte{0xff};
	Durin::FArchiveBulkDataValue Preserved = Loaded;
	Durin::FMemoryReader Corrupt(Bytes, Durin::EArchivePurpose::BulkData);
	Corrupt.SerializeBulkData(Preserved, {});
	ASSERT_TRUE(Corrupt.IsError());
	EXPECT_EQ(Preserved.ContentHash, Loaded.ContentHash);
	EXPECT_TRUE(Preserved.Buffer.SharesStorageWith(Loaded.Buffer));
}

TEST(FArchiveTests, BulkDataPoliciesSkipOrRejectBeforeMutation)
{
	Durin::FArchiveBulkDataValue Value{
		.PayloadId = {1, 1, 1, 1},
		.StoredSize = 0};

	Durin::FArchiveState SkipState;
	SkipState.BulkDataPolicy = Durin::EArchiveBulkDataPolicy::Skip;
	Durin::FByteBuffer Bytes;
	Durin::FMemoryWriter Skip(
		Bytes, Durin::EArchivePurpose::BulkData, SkipState);
	Skip.SerializeBulkData(Value, {});
	EXPECT_FALSE(Skip.IsError());
	EXPECT_TRUE(Bytes.empty());

	Durin::FArchiveState ExternalState;
	ExternalState.BulkDataPolicy = Durin::EArchiveBulkDataPolicy::External;
	Durin::FMemoryWriter External(
		Bytes, Durin::EArchivePurpose::BulkData, ExternalState);
	External.SerializeBulkData(Value, {});
	ASSERT_TRUE(External.IsError());
	EXPECT_EQ(External.GetFailure()->Code,
		Durin::EArchiveFailureCode::UnsupportedCapability);
}

TEST(FArchiveTests, CountingAndHashingPreserveContextDependentByteSelection)
{
	using namespace Durin;
	struct FContextValue
	{
		uint32 Runtime = 17;
		uint32 Editor = 42;
		auto Serialize(FArchive& Ar) -> void
		{
			Ar << Runtime;
			if (!Ar.IsFilterEditorOnly()) Ar << Editor;
			auto Platform = Ar.GetTarget().Platform;
			auto Profile = Ar.GetTarget().Profile;
			SerializeBoundedString(Ar, Platform, 32);
			SerializeBoundedString(Ar, Profile, 32);
			const auto* Format = Ar.GetVersionContext().FindFormat(FName("ContextFixture"));
			const auto* Custom = Ar.GetVersionContext().FindCustom(FGuid{1, 2, 3, 4});
			if (!Format || !Custom)
			{
				Ar.Fail(EArchiveFailureCode::UnsupportedVersion, "Fixture requires version context.");
				return;
			}
			if (Format->Version >= 2) Ar << Runtime;
			if (Custom->Version >= 7) Ar << Editor;
		}
	};
	FContextValue Value;
	FByteBuffer Previous;
	for (bool FilterEditor : {false, true})
	{
		FArchiveState Context{
			.Direction = EArchiveDirection::Load,
			.Capabilities = EArchiveCapability::RemainingPayload,
			.bPersistent = true, .bCooking = true, .bFilterEditorOnly = FilterEditor,
			.BulkDataPolicy = EArchiveBulkDataPolicy::External,
			.Target = {"Win64", FilterEditor ? "Game" : "EditorValidation"}};
		FArchiveVersionContext Versions{
			.Formats = {{FName("ContextFixture"), FilterEditor ? 2u : 1u}},
			.CustomVersions = {{{1, 2, 3, 4}, FilterEditor ? 7 : 6}}};
		FByteBuffer Bytes;
		FMemoryWriter Writer(Bytes, EArchivePurpose::DerivedDataPayload, Context, Versions);
		FCountingArchive Counter(EArchivePurpose::DerivedDataPayload, Context, Versions);
		FHashingArchive Hasher(EArchivePurpose::DerivedDataPayload, Context, Versions);
		for (FArchive* Ar : {static_cast<FArchive*>(&Counter), static_cast<FArchive*>(&Hasher)})
		{
			EXPECT_TRUE(Ar->IsSaving());
			EXPECT_TRUE(Ar->IsPersistent());
			EXPECT_TRUE(Ar->IsCooking());
			EXPECT_EQ(Ar->IsFilterEditorOnly(), FilterEditor);
			EXPECT_EQ(Ar->GetBulkDataPolicy(), EArchiveBulkDataPolicy::External);
			EXPECT_TRUE(Ar->HasCapability(EArchiveCapability::RawBytes | EArchiveCapability::Position));
			EXPECT_FALSE(Ar->HasCapability(EArchiveCapability::RemainingPayload));
		}
		Writer << Value;
		Counter << Value;
		Hasher << Value;
		ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
		ASSERT_FALSE(Counter.IsError()) << Counter.GetError();
		ASSERT_FALSE(Hasher.IsError()) << Hasher.GetError();
		EXPECT_EQ(Counter.Tell(), Bytes.size());
		EXPECT_EQ(Hasher.Tell(), Bytes.size());
		EXPECT_EQ(Hasher.Finalize(), FXxHash128::HashBuffer(Bytes));
		EXPECT_NE(Bytes, Previous);
		Previous = Bytes;
		EXPECT_EQ(Value.Runtime, 17u);
		EXPECT_EQ(Value.Editor, 42u);
	}
}

TEST(FArchiveTests, CustomVersionRegistrationAndUsageKeepFileFactsSeparate)
{
	using namespace Durin;
	const FGuid Guid{0xc057, 1, 2, 3};
	ASSERT_TRUE(FCustomVersionRegistry::Register({Guid, 3, "ArchiveTest"}));
	EXPECT_TRUE(FCustomVersionRegistry::Register({Guid, 3, "ArchiveTest"}));
	EXPECT_FALSE(FCustomVersionRegistry::Register({Guid, 4, "ArchiveTest"}));
	EXPECT_FALSE(FCustomVersionRegistry::Register({{}, 3, "Invalid"}));
	EXPECT_FALSE(FCustomVersionRegistry::Register({{0xc057, 1, 2, 4}, -1, "Invalid"}));
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes);
	Writer.UsingCustomVersion(Guid);
	Writer.UsingCustomVersion(Guid);
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Writer.GetVersionContext().CustomVersions.size(), 1u);
	EXPECT_EQ(Writer.GetVersionContext().FindCustom(Guid)->Version, 3);
	FMemoryReader Reader(Bytes);
	Reader.UsingCustomVersion(Guid);
	EXPECT_EQ(Reader.GetVersionContext().FindCustom(Guid), nullptr);
	const FArchiveVersionContext OldVersions{.CustomVersions = {{Guid, 1}}};
	FMemoryReader OldReader(Bytes, EArchivePurpose::DerivedDataPayload, {}, OldVersions);
	OldReader.UsingCustomVersion(Guid);
	EXPECT_EQ(OldReader.GetVersionContext().FindCustom(Guid)->Version, 1);
	FMemoryWriter Downgrade(Bytes, EArchivePurpose::DerivedDataPayload, {}, OldVersions);
	Downgrade.UsingCustomVersion(Guid);
	EXPECT_TRUE(Downgrade.IsError());
	std::string Error;
	EXPECT_TRUE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{Guid, 1}}, Error));
	EXPECT_FALSE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{Guid, 4}}, Error));
	EXPECT_NE(Error.find("ArchiveTest"), std::string::npos);
	EXPECT_FALSE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{Guid, 1}, FCustomVersion{Guid, 1}}, Error));
	EXPECT_FALSE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{{0xc057, 0, 0, 99}, 1}}, Error));
	const FGuid RangeGuid{0xc057, 0, 0, 42};
	EXPECT_FALSE(FCustomVersionRegistry::Register({RangeGuid, 3, "ArchiveRange", 4}));
	ASSERT_TRUE(FCustomVersionRegistry::Register({RangeGuid, 3, "ArchiveRange", 2}));
	EXPECT_FALSE(FCustomVersionRegistry::Register({RangeGuid, 3, "ArchiveRange", 1}));
	EXPECT_FALSE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{RangeGuid, 1}}, Error));
	EXPECT_TRUE(FCustomVersionRegistry::Validate(std::array{FCustomVersion{RangeGuid, 2}}, Error));
	Writer.UsingCustomVersion({0xc057, 0, 0, 99});
	ASSERT_TRUE(Writer.IsError());
	EXPECT_EQ(Writer.GetFailure()->Code, EArchiveFailureCode::UnsupportedVersion);
}


TEST(FArchiveTests, NativeSharedBuffersPreserveTypeAlignmentAndSubviewLifetime)
{
	struct alignas(64) FElement { uint64 Words[8]; };
	struct alignas(64) FOtherElement { uint64 Words[8]; };
	std::vector<FElement> Values(3);
	Values.reserve(9);
	const auto CapacityBytes = Values.capacity() * sizeof(FElement);
	Values[1].Words[0] = 42;
	const auto* Original = Values.data();
	auto Buffer = Durin::FSharedByteBuffer::TakeNative(std::move(Values));
	auto Native = Buffer.GetNativeView<FElement>();
	ASSERT_TRUE(Native);
	EXPECT_EQ(Native->data(), Original);
	EXPECT_EQ(Native->size(), 3u);
	EXPECT_EQ(Buffer.GetRetainedCapacityBytes(), CapacityBytes);
	EXPECT_EQ(reinterpret_cast<uintptr_t>(Native->data()) % 64, 0u);
	EXPECT_FALSE(Buffer.GetNativeView<FOtherElement>());
	EXPECT_FALSE(Buffer.GetNativeView<uint64>());
	EXPECT_FALSE(Buffer.MakeView(1, sizeof(FElement)).GetNativeView<FElement>());
	EXPECT_FALSE(Buffer.MakeView(0, sizeof(FElement) - 1).GetNativeView<FElement>());
	auto Subview = Buffer.MakeView(sizeof(FElement), sizeof(FElement));
	EXPECT_TRUE(Subview.SharesStorageWith(Buffer));
	EXPECT_EQ(Subview.GetRetainedCapacityBytes(), CapacityBytes);
	EXPECT_TRUE(Subview.MakeView(0, sizeof(FElement)).GetNativeView<FElement>());
	auto Serialized = Durin::FSharedByteBuffer::Copy(Buffer.GetBytes());
	EXPECT_FALSE(Serialized.GetNativeView<FElement>());
	EXPECT_FALSE(Serialized.SharesStorageWith(Buffer));
	Buffer = {};
	Native.reset();
	ASSERT_TRUE(Subview.GetNativeView<FElement>());
	EXPECT_EQ(Subview.GetNativeView<FElement>()->front().Words[0], 42u);
	auto Empty = Durin::FSharedByteBuffer::TakeNative(std::vector<FElement>{});
	EXPECT_TRUE(Empty.GetNativeView<FElement>());
	EXPECT_TRUE(Empty.MakeView(0, 0).GetNativeView<FElement>());
	EXPECT_FALSE(Empty.MakeView(0, 1).GetNativeView<FElement>());
	auto Moved = std::move(Subview);
	EXPECT_TRUE(Subview.GetBytes().empty());
	EXPECT_EQ(Subview.GetRetainedCapacityBytes(), 0u);
	EXPECT_FALSE(Subview.GetNativeView<FElement>());
	ASSERT_TRUE(Moved.GetNativeView<FElement>());
	EXPECT_EQ(Moved.GetNativeView<FElement>()->front().Words[0], 42u);
}

TEST(FArchiveTests, BackpatchPreservesTailAndExplicitTruncationDiscardsIt)
{
	using namespace Durin;
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes, {.MaximumTotalBytes = 8});
	FArchive& Ar = Writer;
	Ar.WriteZeros(4);
	Writer.WriteInteger<uint32>(42);
	const auto End = Ar.Tell();
	Ar.Seek(0);
	Writer.WriteInteger<uint32>(4);
	ASSERT_FALSE(Ar.IsError());
	EXPECT_EQ(Ar.Tell(), 4u);
	EXPECT_EQ(Ar.TotalSize(), End);
	FMemoryReader Reader(Bytes);
	uint32 Value = 0;
	ASSERT_TRUE(Reader.ReadInteger(Value));
	EXPECT_EQ(Value, 4u);
	ASSERT_TRUE(Reader.ReadInteger(Value));
	EXPECT_EQ(Value, 42u);
	Reader.Seek(4);
	EXPECT_EQ(Reader.GetRemainingPayloadBytes(), 4u);
	Writer.Truncate(4);
	EXPECT_EQ(Ar.TotalSize(), 4u);
	EXPECT_EQ(Ar.Tell(), 4u);
	Ar.Seek(5);
	EXPECT_TRUE(Ar.IsError());
	EXPECT_EQ(Ar.Tell(), 4u);
	EXPECT_EQ(Bytes.size(), 4u);
}

TEST(FArchiveTests, AppendAndAlignmentPreserveExistingBytes)
{
	using namespace Durin;
	FByteBuffer Bytes{std::byte{1}};
	FMemoryWriter Writer(Bytes, {}, EMemoryWriteMode::Append);
	SerializeAlignment(Writer, 4096);
	ASSERT_FALSE(Writer.IsError());
	ASSERT_EQ(Bytes.size(), 4096u);
	EXPECT_EQ(Bytes.front(), std::byte{1});
	FMemoryReader Reader(Bytes);
	Reader.Seek(1);
	SerializeAlignment(Reader, 4096);
	EXPECT_TRUE(Reader.IsAtEnd());
}

TEST(FArchiveTests, BoundedPayloadChecksPrecedePrefixAndOverwrite)
{
	using namespace Durin;
	FByteBuffer Bytes(12, std::byte{1});
	const auto Original = Bytes;
	FMemoryWriter Writer(Bytes, {.MaximumTotalBytes = 12});
	Writer.Seek(4);
	FByteBuffer Payload{std::byte{2}};
	SerializeByteBuffer(Writer, Payload, 1);
	EXPECT_TRUE(Writer.IsError());
	EXPECT_EQ(Writer.Tell(), 4u);
	EXPECT_EQ(Bytes, Original);

	FMemoryWriter Strings(Bytes, {.MaximumStringBytes = 3});
	std::string Text = "four";
	Strings << Text;
	EXPECT_TRUE(Strings.IsError());
	EXPECT_EQ(Strings.Tell(), 0u);
	EXPECT_EQ(Bytes, Original);
}

TEST(FArchiveTests, StringLimitDoesNotRestrictAggregatePayload)
{
	using namespace Durin;
	constexpr uint64 Limit = 1024 * 1024;
	FByteBuffer Bytes;
	FMemoryWriter Writer(Bytes, {.MaximumStringBytes = Limit});
	Writer.WriteZeros(Limit + 1);
	ASSERT_FALSE(Writer.IsError());
	Writer.WriteString(std::string(Limit + 1, 'x'));
	EXPECT_TRUE(Writer.IsError());
	EXPECT_EQ(Bytes.size(), Limit + 1);
}
