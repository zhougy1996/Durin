#include "Serialization/CompactBinary.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	static_assert(std::is_trivially_copyable_v<FCbFieldView>);
	static_assert(std::is_trivially_copyable_v<FCbObjectView>);
	static_assert(std::is_trivially_copyable_v<FCbArrayView>);
	static_assert(std::is_trivially_copyable_v<FCbFieldViewIterator>);

	auto Bytes(std::initializer_list<uint8> Values) -> FSharedByteBuffer
	{
		FByteBuffer Buffer;
		Buffer.reserve(Values.size());
		for (const uint8 Value : Values) Buffer.push_back(std::byte(Value));
		return FSharedByteBuffer::Take(std::move(Buffer));
	}
}

TEST(FCompactBinaryTests, OwnedChildrenShareValidatedStorageAfterRootRelease)
{
	FCbObject Child;
	{
		FCbWriter Root;
		Root.BeginObject("Child");
		Root.BeginArray("Items");
		for (uint32 Index = 0; Index < 5000; ++Index) Root.AddUInt64(Index);
		Root.EndArray();
		Root.EndObject();
		const auto Encoded = Root.SaveObject().GetBytes();
		const auto Loaded = FCbObject::TryLoad(Encoded);
		ASSERT_TRUE(Loaded);
		Child = Loaded->Find("Child").AsObject();
		ASSERT_TRUE(Child.IsValid());
		EXPECT_TRUE(Child.GetBytes().SharesStorageWith(Encoded));
	}
	auto Field = Child.GetView().Find("Items");
	EXPECT_FALSE(Field.AsObjectView().IsValid());
	EXPECT_EQ(Field.GetError(), ECbFieldError::TypeError);
	const auto Array = Child.Find("Items").AsArray();
	ASSERT_TRUE(Array.IsValid());
	EXPECT_TRUE(Array.GetBytes().SharesStorageWith(Child.GetBytes()));
	const auto Values = Field.AsArrayView();
	EXPECT_FALSE(Field.HasError());
	ASSERT_EQ(Values.Num(), 5000u);
	EXPECT_EQ(Values.At(4999).AsUInt64(), 4999u);
	EXPECT_FALSE(Values.At(5000).IsValid());
	uint32 Index = 0;
	for (auto Item : Values)
	{
		ASSERT_EQ(Item.AsUInt64(), Index);
		++Index;
	}
	EXPECT_EQ(Index, Values.Num());
	EXPECT_EQ(Values.At(0).GetBytes().data(), Array.At(0).GetBytes().data());
}

TEST(FCompactBinaryTests, EmptyContainersHaveNoFields)
{
	FCbWriter Writer;
	Writer.BeginArray("Items");
	Writer.EndArray();
	const auto Object = Writer.SaveObject();
	const auto Root = Object.GetView();
	const auto Items = Root.Find("Items").AsArrayView();
	ASSERT_TRUE(Items.IsValid());
	EXPECT_EQ(Items.Num(), 0u);
	EXPECT_TRUE(Items.begin() == Items.end());
	EXPECT_FALSE(Items.At(0).IsValid());
	const auto Missing = Root.Find("Missing").AsObjectView();
	EXPECT_EQ(Missing.Num(), 0u);
	EXPECT_FALSE(Missing.Find("Name").IsValid());
}

TEST(FCompactBinaryTests, ObjectHasGoldenLittleEndianBytes)
{
	FCbWriter Writer;
	Writer.AddBool(true, "a");
	auto Object = Writer.SaveObject();
	const auto Expected = Bytes({
		0x0a, 0, 0, 0, 0, 0x13, 0, 0, 0, 0, 0, 0, 0,
		1, 0, 0, 0,
		0x01, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 'a', 1});
	EXPECT_TRUE(std::ranges::equal(Object.GetBytes().GetBytes(), Expected.GetBytes()));
	EXPECT_EQ(Object.GetView().Find("a").AsBool(), true);
}

TEST(FCompactBinaryTests, RoundTripsAllKindsInInsertionOrder)
{
	FCbWriter ArrayWriter;
	ArrayWriter.AddNull();
	ArrayWriter.AddString("item");
	auto Array = ArrayWriter.SaveArray();

	FCbObjectId Id{};
	Id.Bytes[11] = 7;
	FCbWriter Writer;
	Writer.AddArray(Array.GetView(), "z");
	Writer.AddUInt64(42, "u");
	Writer.AddInt64(-42, "i");
	Writer.AddFloat32(1.25f, "f32");
	Writer.AddFloat64(2.5, "f64");
	Writer.AddBinary(Bytes({1, 2, 3}).GetBytes(), "bin");
	Writer.AddObjectId(Id, "id");
	auto Object = Writer.SaveObject();

	auto Loaded = FCbObject::TryLoad(Object.GetBytes());
	ASSERT_TRUE(Loaded);
	const auto View = Loaded->GetView();
	EXPECT_EQ(View.Num(), 7u);
	auto Unsigned = View.Find("u");
	EXPECT_EQ(Unsigned.GetName(), "u");
	EXPECT_EQ(Unsigned.AsInt64(-1), 42);
	EXPECT_EQ(Unsigned.AsDouble(), 42.0);
	EXPECT_EQ(Unsigned.AsUInt64(7), 42u);
	EXPECT_EQ(View.Find("i").AsInt64(), -42);
	EXPECT_EQ(View.Find("f32").AsFloat(), 1.25f);
	EXPECT_EQ(View.Find("f64").AsDouble(), 2.5);
	EXPECT_EQ(View.Find("id").AsObjectId(), Id);
	EXPECT_EQ(View.Find("z").AsArrayView().At(1).AsString(), "item");
	EXPECT_FALSE(View.Find("missing").IsValid());
	EXPECT_FALSE(View.Find("zz").IsValid());
	constexpr std::array<std::string_view, 7> Names{"z", "u", "i", "f32", "f64", "bin", "id"};
	EXPECT_TRUE(std::ranges::equal(View, Names, {}, &FCbFieldView::GetName));
}

TEST(FCompactBinaryTests, NumericReadsReportOnlyTheLastConversion)
{
	FCbWriter Writer;
	Writer.AddInt64(-1, "negative");
	Writer.AddInt64(255, "byte");
	Writer.AddUInt64(UINT64_MAX, "max");
	Writer.AddInt64(INT64_MIN, "min");
	Writer.AddFloat32(1.25f, "single");
	Writer.AddFloat64(2.5, "double");
	const auto Object = Writer.SaveObject();
	const auto View = Object.GetView();

	auto Byte = View.Find("byte");
	EXPECT_EQ(Byte.AsInt8(7), 7);
	EXPECT_EQ(Byte.GetError(), ECbFieldError::RangeError);
	EXPECT_EQ(Byte.AsUInt8(), 255);
	EXPECT_FALSE(Byte.HasError());
	auto Negative = View.Find("negative");
	EXPECT_EQ(Negative.AsUInt64(9), 9u);
	EXPECT_EQ(Negative.GetError(), ECbFieldError::RangeError);
	auto Max = View.Find("max");
	EXPECT_EQ(Max.AsInt64(-1), -1);
	EXPECT_EQ(Max.GetError(), ECbFieldError::RangeError);
	EXPECT_EQ(Max.AsUInt64(), UINT64_MAX);
	EXPECT_EQ(View.Find("min").AsDouble(1), 1.0);

	EXPECT_EQ(View.Find("single").AsDouble(), 1.25);
	auto Double = View.Find("double");
	EXPECT_EQ(Double.AsFloat(3), 3.0f);
	EXPECT_EQ(Double.GetError(), ECbFieldError::RangeError);
	EXPECT_EQ(Double.AsInt32(5), 5);
	EXPECT_EQ(Double.GetError(), ECbFieldError::TypeError);
	EXPECT_EQ(Double.AsDouble(), 2.5);
	EXPECT_FALSE(Double.HasError());
}

TEST(FCompactBinaryTests, IntegerToFloatUsesMantissaWidth)
{
	constexpr int64 SingleLimit = int64{1} << 24;
	constexpr uint64 DoubleLimit = uint64{1} << 53;
	FCbWriter Writer;
	Writer.AddInt64(1 - SingleLimit);
	Writer.AddInt64(-SingleLimit);
	Writer.AddUInt64(DoubleLimit - 1);
	Writer.AddUInt64(DoubleLimit);
	const auto Array = Writer.SaveArray();
	const auto View = Array.GetView();
	EXPECT_EQ(View.At(0).AsFloat(), float(1 - SingleLimit));
	EXPECT_EQ(View.At(1).AsFloat(1), 1.0f);
	EXPECT_EQ(View.At(2).AsDouble(), double(DoubleLimit - 1));
	auto Outside = View.At(3);
	EXPECT_EQ(Outside.AsDouble(1), 1.0);
	EXPECT_EQ(Outside.GetError(), ECbFieldError::RangeError);
}

TEST(FCompactBinaryTests, EmptyPayloadsRemainDistinctFromMissingFields)
{
	FCbWriter Writer;
	Writer.AddString("", "Text");
	Writer.AddBinary({}, "Data");
	Writer.AddNull("Null");
	const auto Object = Writer.SaveObject();
	const auto View = Object.GetView();
	const auto Fallback = Bytes({1});
	EXPECT_EQ(View.Find("Text").AsString("missing"), "");
	EXPECT_EQ(View.Find("Missing").AsString("missing"), "missing");
	EXPECT_TRUE(View.Find("Data").AsBinaryView(Fallback.GetBytes()).empty());
	EXPECT_EQ(View.Find("Null").AsBinaryView(Fallback.GetBytes()).data(), Fallback.data());
	const auto Null = View.Find("Null");
	ASSERT_TRUE(Null.IsValid());
	EXPECT_EQ(Null.GetType(), ECbFieldType::Null);
	EXPECT_EQ(Null.GetName(), "Null");
	EXPECT_TRUE(FCbField::TryLoad(Object.Find("Null").GetBytes()));
	EXPECT_FALSE(View.Find("Missing").IsValid());
}

TEST(FCompactBinaryTests, BorrowedAndOwnedBinaryUseTheSamePayload)
{
	FSharedByteBuffer Payload;
	{
		FCbWriter Writer;
		Writer.AddBinary(Bytes({4, 5, 6}).GetBytes(), "payload");
		const auto Object = Writer.SaveObject();
		auto Field = Object.GetView().Find("payload");
		const auto Borrowed = Field.AsBinaryView();
		ASSERT_EQ(Borrowed.size(), 3u);
		Payload = Object.Find("payload").AsBinary();
		EXPECT_EQ(Payload.data(), Borrowed.data());
		EXPECT_TRUE(Payload.SharesStorageWith(Object.GetBytes()));
		EXPECT_FALSE(FCbField::MakeView(Field, Payload).IsValid());
	}
	EXPECT_TRUE(std::ranges::equal(Payload.GetBytes(), Bytes({4, 5, 6}).GetBytes()));
}

TEST(FCompactBinaryTests, ImportedAndInlineObjectsHaveTheSameEncoding)
{
	FCbWriter Writer;
	Writer.AddString("text", "S");
	Writer.AddBinary(Bytes({1, 2, 3}).GetBytes(), "V");
	const auto Child = Writer.SaveObject();
	Writer.AddObject(Child.GetView(), "M");
	const auto Imported = Writer.SaveObject();
	Writer.BeginObject("M");
	Writer.AddString("text", "S");
	Writer.AddBinary(Bytes({1, 2, 3}).GetBytes(), "V");
	Writer.EndObject();
	const auto Direct = Writer.SaveObject();
	const auto Encoded = Imported.GetBytes();
	EXPECT_TRUE(std::ranges::equal(Direct.GetBytes().GetBytes(), Encoded.GetBytes()));
}

TEST(FCompactBinaryTests, RejectsExcessiveNestingOnLoad)
{
	FCbWriter Writer;
	constexpr uint32 Levels = 1024;
	for (uint32 I = 0; I < Levels; ++I) Writer.BeginArray();
	for (uint32 I = 0; I < Levels; ++I) Writer.EndArray();
	EXPECT_FALSE(FCbArray::TryLoad(Writer.SaveArray().GetBytes()));
}

TEST(FCompactBinaryTests, VariableLengthFieldsUseTheSuppliedBuffer)
{
	const std::string Data(4 * 1024 * 1024 + 1, 'x');
	const auto Text = std::string_view(Data).substr(0, 1024 * 1024 + 1);
	FCbWriter Writer;
	Writer.AddString(Text, Text);
	Writer.AddBinary(std::as_bytes(std::span(Data)), "Data");
	const auto Loaded = FCbObject::TryLoad(Writer.SaveObject().GetBytes());
	ASSERT_TRUE(Loaded);
	const auto View = Loaded->GetView();
	EXPECT_EQ(View.Find(Text).AsString().size(), Text.size());
	EXPECT_EQ(View.Find("Data").AsBinaryView().size(), Data.size());
}

TEST(FCompactBinaryTests, RejectsMalformedFieldsOnLoad)
{
	EXPECT_FALSE(FCbField::TryLoad({}));
	EXPECT_FALSE(FCbField::TryLoad(Bytes({0x0a})));
	// Neither the name nor the payload may extend beyond the enclosing field.
	EXPECT_FALSE(FCbField::TryLoad(Bytes({uint8(ECbFieldType::String), 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0})));
	EXPECT_FALSE(FCbField::TryLoad(Bytes({uint8(ECbFieldType::Binary), 0, 0, 0, 0,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff})));
	FCbWriter Number;
	Number.AddFloat64(1.0);
	const auto Array = Number.SaveArray().GetBytes();
	FByteBuffer WrongWidth(Array.begin(), Array.end());
	// The array header and count occupy 17 bytes. The child still carries eight bytes.
	WrongWidth[17] = std::byte(ECbFieldType::Float32);
	EXPECT_FALSE(FCbArray::TryLoad(FSharedByteBuffer::Take(std::move(WrongWidth))));
	FByteBuffer Uncounted(Array.begin(), Array.end());
	Uncounted[13] = std::byte{}; // The declared zero elements leave trailing data inside the array.
	EXPECT_FALSE(FCbArray::TryLoad(FSharedByteBuffer::Take(std::move(Uncounted))));
	FByteBuffer Overcounted(Array.begin(), Array.end());
	std::fill_n(Overcounted.begin() + 13, sizeof(uint32), std::byte{0xff});
	EXPECT_FALSE(FCbArray::TryLoad(FSharedByteBuffer::Take(std::move(Overcounted))));
	FByteBuffer Trailing(Array.begin(), Array.end());
	Trailing.push_back(std::byte{});
	EXPECT_FALSE(FCbArray::TryLoad(FSharedByteBuffer::Take(std::move(Trailing))));
}

TEST(FCompactBinaryTests, RoundTripsLengthDelimitedBytesAndNonFiniteFloats)
{
	constexpr std::string_view Name{"x\0\xff", 3};
	constexpr std::string_view Text{"\xff\0y", 3};
	FCbWriter Writer;
	Writer.AddString(Text, Name);
	Writer.AddFloat32(std::numeric_limits<float>::infinity(), "Infinity");
	Writer.AddFloat64(std::numeric_limits<double>::quiet_NaN(), "NaN");
	const auto Encoded = Writer.SaveObject().GetBytes();
	const auto Loaded = FCbObject::TryLoad(Encoded);
	ASSERT_TRUE(Loaded);
	const auto View = Loaded->GetView();
	EXPECT_EQ(View.Find(Name).AsString(), Text);
	EXPECT_EQ(View.Find("Infinity").AsFloat(), std::numeric_limits<float>::infinity());
	EXPECT_TRUE(std::isnan(View.Find("NaN").AsDouble()));
}

TEST(FCompactBinaryTests, LookupReturnsTheFirstMatchAndIterationRetainsAllFields)
{
	FCbWriter Writer;
	Writer.AddBool(true, "a");
	Writer.AddNull("b");
	const auto Encoded = Writer.SaveObject().GetBytes();
	FByteBuffer Bytes(Encoded.begin(), Encoded.end());
	Bytes.back() = std::byte{'a'}; // The final null field ends with its name.
	const auto Loaded = FCbObject::TryLoad(FSharedByteBuffer::Take(std::move(Bytes)));
	ASSERT_TRUE(Loaded);
	const auto View = Loaded->GetView();
	EXPECT_TRUE(View.Find("a").AsBool());
	constexpr std::array Types{ECbFieldType::Bool, ECbFieldType::Null};
	EXPECT_TRUE(std::ranges::equal(View, Types, {}, &FCbFieldView::GetType));
}
