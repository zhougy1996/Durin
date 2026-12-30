#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
#include "Misc/FileTime.h"
#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	auto PathLongerThan(
		const std::filesystem::path& Root,
		std::string_view FileName,
		size_t MinimumLength
	) -> std::filesystem::path
	{
		std::filesystem::path Parent = std::filesystem::absolute(Root).lexically_normal();
		const std::filesystem::path FileNamePath(FileName);
		for (size_t Index = 0; (Parent / FileNamePath).native().size() <= MinimumLength; ++Index)
		{
			Parent /= std::format("cache-segment-{:04}-abcdefgh", Index);
		}
		return Parent / FileNamePath;
	}
}

TEST(FBinaryFormatTests, SerializesDeterministicallyAndRejectsIncompatibleOrUnboundedData)
{
	constexpr uint32 Magic = 0x48434143;
	auto MakeBytes = [] {
		Durin::FByteBuffer WriterStorage;
		Durin::FMemoryWriter Writer(WriterStorage);
		WriteBinaryHeader(Writer, {Magic, 3, 2});
		Writer.WriteString("/Game/Textures/Test");
		Writer.WriteInteger<uint64>(42);
		Writer.WriteInteger<int64>(-123456789);
		Writer.WriteBytes(std::array<std::byte, 3>{std::byte{7}, std::byte{8}, std::byte{9}});
		return WriterStorage;
	};

	const Durin::FByteBuffer First = MakeBytes();
	const Durin::FByteBuffer Second = MakeBytes();
	EXPECT_EQ(First, Second);

	Durin::FMemoryReader Reader(First);
	ASSERT_TRUE(ReadAndValidateBinaryHeader(Reader, Magic, 3, 2));
	std::string Path;
	uint64 Size = 0;
	int64 Ticks = 0;
	Durin::FByteBuffer Payload;
	EXPECT_TRUE(Reader.ReadString(Path));
	EXPECT_TRUE(Reader.ReadInteger<uint64>(Size));
	EXPECT_TRUE(Reader.ReadInteger<int64>(Ticks));
	EXPECT_TRUE(Reader.ReadBuffer(Payload, 3, 3));
	EXPECT_TRUE(Reader.IsAtEnd());
	EXPECT_EQ(Path, "/Game/Textures/Test");
	EXPECT_EQ(Size, 42);
	EXPECT_EQ(Ticks, -123456789);
	EXPECT_EQ(Payload, (Durin::FByteBuffer{std::byte{7}, std::byte{8}, std::byte{9}}));

	Durin::FMemoryReader WrongVersion(First);
	EXPECT_FALSE(ReadAndValidateBinaryHeader(WrongVersion, Magic, 4, 2));

	Durin::FByteBuffer OversizedStorage;
	Durin::FMemoryWriter Oversized(OversizedStorage);
	Oversized.WriteInteger<uint64>(Durin::MaximumBinaryStringBytes + 1);
	Durin::FMemoryReader Bounded(OversizedStorage);
	EXPECT_FALSE(Bounded.ReadString(Path));
	Durin::FMemoryReader BoundedBytes(First);
	EXPECT_FALSE(BoundedBytes.ReadBuffer(Payload, First.size() + 1, First.size() + 1));
}

TEST(FFileTimeTests, StableFileTicksRoundTripAtNanosecondPrecision)
{
	constexpr int64 ExpectedTicks = -1234567890100;
	const auto Time = std::filesystem::file_time_type{
		std::chrono::duration_cast<std::filesystem::file_time_type::duration>(std::chrono::nanoseconds(ExpectedTicks))};
	const int64 Ticks = Durin::FileTime::ToStableTicks(Time);
	EXPECT_EQ(Ticks, ExpectedTicks);
	EXPECT_EQ(Durin::FileTime::ToStableTicks(Durin::FileTime::FromStableTicks(Ticks)), Ticks);
}

TEST(FBinaryFormatTests, SerializedDataRoundTripsBeyondMaxPath)
{
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "LongDerivedDataCache";
	const std::filesystem::path Path = PathLongerThan(Root, "Index.bin", 300);
	ASSERT_GT(Path.native().size(), 260);

	Durin::FByteBuffer WriterStorage;
	Durin::FMemoryWriter Writer(WriterStorage);
	WriteBinaryHeader(Writer, {0x48434143, 7, 3});
	Writer.WriteString("/Game/LongPath/Texture");
	Writer.WriteBytes(std::array<std::byte, 4>{
		std::byte{3}, std::byte{1}, std::byte{4}, std::byte{1}});
	const Durin::FByteBuffer Expected = std::move(WriterStorage);

	auto Saved = Durin::FFileHelper::SaveArrayToFileAtomically(Expected, Path);
	ASSERT_TRUE(Saved) << Saved.error().GetMessage();

	Durin::FByteBuffer Stored;
	auto StoredRead = Durin::FFileHelper::LoadFileToArray(Path);
	ASSERT_TRUE(StoredRead) << StoredRead.error().GetMessage();
	Stored = std::move(*StoredRead);
	Durin::FMemoryReader Reader(Stored);
	std::string Identity;
	Durin::FByteBuffer Payload;
	ASSERT_TRUE(ReadAndValidateBinaryHeader(Reader, 0x48434143, 7, 3));
	ASSERT_TRUE(Reader.ReadString(Identity));
	ASSERT_TRUE(Reader.ReadBuffer(Payload, 4, 4));
	EXPECT_TRUE(Reader.IsAtEnd());
	EXPECT_EQ(Identity, "/Game/LongPath/Texture");
	EXPECT_EQ(Payload, (Durin::FByteBuffer{
		std::byte{3}, std::byte{1}, std::byte{4}, std::byte{1}}));

	std::error_code CleanupError;
	Durin::Testing::RemoveTestWorkDirectory(Root, CleanupError);
	EXPECT_FALSE(CleanupError);
}

TEST(FBinaryFormatTests, FixedWidthPrimitivesAndRegionsPreserveCanonicalBytes)
{
	Durin::FByteBuffer WriterStorage;
	Durin::FMemoryWriter Writer(WriterStorage);
	Writer.WriteInteger<uint16>(0x1234);
	Writer.WriteInteger<int32>(-2);
	Writer.WriteFloat<float>(-0.0f);
	EXPECT_EQ(WriterStorage, (Durin::FByteBuffer{
		std::byte{0x34}, std::byte{0x12},
		std::byte{0xfe}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
		std::byte{0x00}, std::byte{0x00}, std::byte{0x00}, std::byte{0x80}}));

	Durin::FMemoryReader Reader(WriterStorage);
	uint16 Unsigned16 = 0;
	int32 Signed32 = 0;
	float Float32 = 0.0f;
	ASSERT_TRUE(Reader.ReadInteger<uint16>(Unsigned16));
	ASSERT_TRUE(Reader.ReadInteger<int32>(Signed32));
	ASSERT_TRUE(Reader.ReadFloat(Float32));
	EXPECT_EQ(Unsigned16, 0x1234);
	EXPECT_EQ(Signed32, -2);
	EXPECT_TRUE(std::signbit(Float32));
	EXPECT_TRUE(Reader.IsAtEnd());

	uint32 RandomAccess = 7;
	EXPECT_TRUE(Durin::ReadLittleEndianAt(WriterStorage, 2, RandomAccess));
	EXPECT_EQ(RandomAccess, 0xfffffffeu);
	EXPECT_FALSE(Durin::ReadLittleEndianAt(WriterStorage, WriterStorage.size() - 1, RandomAccess));
	EXPECT_EQ(RandomAccess, 0xfffffffeu);

	Durin::FMemoryReader Regions(WriterStorage);
	Durin::FByteView Region;
	ASSERT_TRUE(Regions.ReadRegion(2, Region, 2));
	EXPECT_TRUE(std::ranges::equal(
		Region, Durin::FByteView(WriterStorage).first(2)));
	EXPECT_FALSE(Regions.ReadRegion(3, Region, 2));
	EXPECT_TRUE(Region.empty());
	EXPECT_EQ(Regions.GetRemainingPayloadBytes(), WriterStorage.size() - 2);
}

TEST(FBinaryFormatTests, GenericIntegersByteOrderAndFixedLayoutsRoundTrip)
{
	Durin::FByteBuffer WriterStorage;
	Durin::FMemoryWriter Writer(WriterStorage);
	Writer.WriteInteger(uint32{0x12345678}, Durin::EBinaryByteOrder::BigEndian);
	Writer.WriteInteger(int16{-2});
	const Durin::FGuid Guid{0x01020304, 0x11121314, 0x21222324, 0x31323334};
	const Durin::FXxHash128 Hash{0x0102030405060708ull, 0x1112131415161718ull};
	Writer.WriteGuid(Guid);
	Writer.WriteHash128(Hash);
	EXPECT_EQ(Writer.Tell(), 38);
	EXPECT_TRUE(std::ranges::equal(Durin::FByteView(WriterStorage).first(4),
		(std::array<std::byte, 4>{std::byte{0x12}, std::byte{0x34}, std::byte{0x56}, std::byte{0x78}})));

	Durin::FMemoryReader Reader(WriterStorage);
	uint32 BigEndian = 0;
	int16 Signed = 0;
	Durin::FGuid DecodedGuid;
	Durin::FXxHash128 DecodedHash;
	EXPECT_TRUE(Reader.ReadInteger(BigEndian, Durin::EBinaryByteOrder::BigEndian));
	EXPECT_EQ(Reader.Tell(), 4);
	EXPECT_TRUE(Reader.ReadInteger(Signed));
	EXPECT_TRUE(Reader.ReadGuid(DecodedGuid));
	EXPECT_TRUE(Reader.ReadHash128(DecodedHash));
	EXPECT_TRUE(Reader.IsAtEnd());
	EXPECT_EQ(BigEndian, 0x12345678u);
	EXPECT_EQ(Signed, -2);
	EXPECT_EQ(DecodedGuid, Guid);
	EXPECT_EQ(DecodedHash, Hash);
}

TEST(FBinaryFormatTests, VarIntsUseCanonicalEncodingAndPreserveOutputsOnFailure)
{
	Durin::FByteBuffer WriterStorage;
	Durin::FMemoryWriter Writer(WriterStorage);
	for (const uint64 Value : {0ull, 127ull, 128ull, std::numeric_limits<uint64>::max()})
		Writer.WriteVarUInt(Value);
	for (const int64 Value : {std::numeric_limits<int64>::min(), -1ll, 0ll, 1ll,
		std::numeric_limits<int64>::max()})
		Writer.WriteVarInt(Value);

	Durin::FMemoryReader Reader(WriterStorage);
	for (const uint64 Expected : {0ull, 127ull, 128ull, std::numeric_limits<uint64>::max()})
	{
		uint64 Actual = 7;
		ASSERT_TRUE(Reader.ReadVarUInt(Actual));
		EXPECT_EQ(Actual, Expected);
	}
	for (const int64 Expected : {std::numeric_limits<int64>::min(), -1ll, 0ll, 1ll,
		std::numeric_limits<int64>::max()})
	{
		int64 Actual = 7;
		ASSERT_TRUE(Reader.ReadVarInt(Actual));
		EXPECT_EQ(Actual, Expected);
	}
	EXPECT_TRUE(Reader.IsAtEnd());

	const std::array NonCanonical{std::byte{0x80}, std::byte{0x00}};
	Durin::FMemoryReader NonCanonicalReader(NonCanonical);
	uint64 Unchanged = 42;
	EXPECT_FALSE(NonCanonicalReader.ReadVarUInt(Unchanged));
	EXPECT_EQ(Unchanged, 42);

	const std::array Overflow{
		std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
		std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0x02}};
	Durin::FMemoryReader OverflowReader(Overflow);
	EXPECT_FALSE(OverflowReader.ReadVarUInt(Unchanged));
	EXPECT_EQ(Unchanged, 42);
}

TEST(FBinaryFormatTests, ConfiguredTotalAndFieldLimitsFailWithoutPartialWrites)
{
	Durin::FByteBuffer TotalBoundedStorage;
	Durin::FMemoryWriter TotalBounded(TotalBoundedStorage, {5, 16});
	TotalBounded.WriteInteger<uint32>(0x01020304);
	TotalBounded.WriteInteger<uint16>(7);
	EXPECT_TRUE(TotalBounded.IsError());
	EXPECT_EQ(TotalBounded.Tell(), 4);

	Durin::FByteBuffer WriterStorage;
	Durin::FMemoryWriter Writer(WriterStorage, {8, 4});
	Writer.WriteInteger<uint32>(0x01020304);
	Writer.WriteBytes(std::array<std::byte, 5>{});
	EXPECT_TRUE(Writer.IsError());
	EXPECT_EQ(Writer.Tell(), 4);
	Writer.WriteInteger<uint32>(7);
	EXPECT_EQ(Writer.Tell(), 4);

	const auto& First = WriterStorage;
	Durin::FMemoryReader TooLarge(First, {3, 4});
	uint32 Value = 99;
	EXPECT_TRUE(TooLarge.IsError());
	EXPECT_FALSE(TooLarge.ReadInteger<uint32>(Value));
	EXPECT_EQ(Value, 99u);

	Durin::FMemoryReader FieldBounded(First, {4, 3});
	Durin::FByteView Region;
	EXPECT_FALSE(FieldBounded.ReadRegion(4, Region, 4));
	EXPECT_EQ(FieldBounded.Tell(), 0);
}

TEST(FBinaryFormatTests, ReservedCapacityKeepsEncodingAndEnforcesTotalBound)
{
	Durin::FByteBuffer ReservedStorage;
	Durin::FMemoryWriter Reserved(ReservedStorage, {32, 16});
	Durin::FByteBuffer OrdinaryStorage;
	Durin::FMemoryWriter Ordinary(OrdinaryStorage, {32, 16});
	Reserved.Reserve(32);
	EXPECT_EQ(Reserved.Tell(), 0u);
	for (auto* Writer : {&Reserved, &Ordinary})
	{
		Writer->WriteInteger<uint32>(0x01020304);
		Writer->WriteString("payload");
	}
	EXPECT_EQ(ReservedStorage, OrdinaryStorage);
	const auto Size = Reserved.Tell();
	Reserved.Reserve(33);
	EXPECT_TRUE(Reserved.IsError());
	Reserved.WriteInteger<uint32>(7);
	EXPECT_EQ(Reserved.Tell(), Size);
	EXPECT_EQ(ReservedStorage, OrdinaryStorage);
}
