#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "DObject/CanonicalMapKey.h"
#include "DObject/Class.h"
#include "DObject/AssetPath.h"
#include "DObject/Internal/AsyncPackageLoader.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/PackageLinker.h"
#include "DObject/PackageFormat.h"
#include "DObject/PropertyTypeName.h"
#include "DObject/SoftObjectPtr.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"

#include <barrier>
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace
{
	namespace Package = Durin::ObjectPackage;
	using Package::FPropertyTypeName;
	using Package::EValueKind;

	auto Bytes(std::initializer_list<uint8> Values) -> Durin::FByteBuffer
	{
		Durin::FByteBuffer Result;
		for (uint8 Value : Values) Result.push_back(static_cast<std::byte>(Value));
		return Result;
	}

	auto Token(Package::EValueKind Kind, Package::FSerializedValue Value)
		-> Durin::FByteBuffer
	{
		Durin::FByteBuffer Result;
		const auto Status = Package::BuildCanonicalMapKeyToken(FPropertyTypeName::TryIntern(Kind), Value, Result);
		EXPECT_TRUE(Status) << Package::ToString(Status.error());
		return Result;
	}

	auto PathMountFixture() -> Durin::Testing::FScopedMountRegistryFixture
	{
		const std::array Definitions{
			Durin::FMountPoint{
				.VirtualRoot = "/Game/",
				.Owner = Durin::EMountOwner::Test,
				.Root = std::filesystem::current_path(),
			},
		};
		return Durin::Testing::FScopedMountRegistryFixture(Definitions);
	}
}

TEST(FPropertyTypeNameTests, InternsExactTypeIdentityAndOrderedParameters)
{
	using T = Package::FPropertyTypeName;
	using K = Package::EValueKind;
	const auto Key = T::TryIntern(K::Enum, "Example::Key", uint64(K::I16));
	const auto Value = T::TryIntern(K::Struct, "Example::Data", 2);
	const auto Map = T::TryIntern(K::Map, {}, 0, std::array{Key, Value});
	ASSERT_FALSE(Map.IsEmpty());
	EXPECT_EQ(Map.GetKind(), K::Map);
	EXPECT_EQ(Map.GetParameterCount(), 2);
	EXPECT_EQ(Map.GetParameter(0), Key);
	EXPECT_EQ(Map.GetParameter(1), Value);
	EXPECT_TRUE(Map.GetParameter(-1).IsEmpty());
	EXPECT_TRUE(Map.GetParameter(2).IsEmpty());
	EXPECT_EQ(Value.GetNumericParameter(), 2u);
	EXPECT_EQ(Value.GetQualifiedName(), "Example::Data");
	EXPECT_EQ(Value, T::TryIntern(K::Struct, std::string("Example::Data"), 2));
	EXPECT_NE(Value, T::TryIntern(K::Struct, "Example::data", 2));
	EXPECT_NE(Value, T::TryIntern(K::Struct, "Example::Data", 1));
	EXPECT_NE(Map, T::TryIntern(K::Map, {}, 0, std::array{Value, Key}));
	EXPECT_NE(Key, T::TryIntern(K::Enum, "Example::Key", uint64(K::U16)));
	EXPECT_NE(T::TryIntern(K::U16), T::TryIntern(K::U32));
	EXPECT_NE(T::TryIntern(K::U16), T::TryIntern(K::I16));
	EXPECT_NE(T::TryIntern(K::HardReference, "A"), T::TryIntern(K::SoftReference, "A"));
	EXPECT_NE(T::TryIntern(K::HardReference, "A"), T::TryIntern(K::HardReference, "B"));
	EXPECT_NE(T::TryIntern(K::FixedArray, {}, 3, std::array{Key}),
		T::TryIntern(K::FixedArray, {}, 4, std::array{Key}));
}

TEST(FPropertyTypeNameTests, BoundsExternalDescriptionsBeforeInsertion)
{
	using T = Package::FPropertyTypeName;
	using K = Package::EValueKind;
	const auto Leaf = T::TryIntern(K::F32);
	EXPECT_TRUE(T{}.IsEmpty());
	EXPECT_TRUE(T{}.GetParameter(0).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Array).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Array, {}, 0, std::array{T{}}).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Map, {}, 0, std::array{Leaf}).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Struct, "S", 0, std::array{Leaf}).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Enum, "E", uint64(K::F32)).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::FixedArray, {}, 0, std::array{Leaf}).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Struct, "").IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Struct, "\xff").IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Struct, std::string_view("A\0B", 3)).IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Struct, std::string(Package::DastMaximumStringBytes + 1, 'X')).IsEmpty());

	auto Deep = Leaf;
	for (uint32 Depth = 0; Depth < Package::DastMaximumValueDepth; ++Depth)
		Deep = T::TryIntern(K::Array, {}, 0, std::array{Deep});
	ASSERT_FALSE(Deep.IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Array, {}, 0, std::array{Deep}).IsEmpty());
	auto Wide = Leaf;
	for (uint64 Count = 1; Count * 2 + 1 <= Package::DastMaximumTableEntries; Count = Count * 2 + 1)
		Wide = T::TryIntern(K::Map, {}, 0, std::array{Wide, Wide});
	ASSERT_FALSE(Wide.IsEmpty());
	EXPECT_TRUE(T::TryIntern(K::Map, {}, 0, std::array{Wide, Wide}).IsEmpty());
}

TEST(FPropertyTypeNameTests, ConcurrentFirstInsertionAndGrowthPreserveIdentityAndViews)
{
	using T = Package::FPropertyTypeName;
	using K = Package::EValueKind;
	const auto Original = T::TryIntern(K::Struct, "Durin::StablePropertyTypeName");
	ASSERT_FALSE(Original.IsEmpty());
	const std::string_view Name = Original.GetQualifiedName();
	std::array<T, 8> Results{};
	std::barrier Start(static_cast<std::ptrdiff_t>(Results.size()));
	std::vector<std::jthread> Workers;
	for (size_t Index = 0; Index < Results.size(); ++Index)
		Workers.emplace_back([&, Index]
		{
			Start.arrive_and_wait();
			const auto Shared = T::TryIntern(K::Array, {}, 0, std::array{Original});
			for (uint32 I = 0; I < 1100; ++I)
			{
				const auto Unique = T::TryIntern(K::Struct, "Durin::Growing", Index * 1100 + I);
				if (Unique.IsEmpty() || Shared.GetParameter(0) != Original
					|| Original.GetQualifiedName() != Name || Name != "Durin::StablePropertyTypeName") return;
			}
			Results[Index] = Shared;
		});
	Workers.clear();
	ASSERT_FALSE(Results.front().IsEmpty());
	for (const auto Result : Results) EXPECT_EQ(Result, Results.front());
	EXPECT_EQ(Original.GetQualifiedName().data(), Name.data());
}

TEST(FPathIdentityContractTests, DistinctStructuralKindsRoundTripCanonically)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FPackagePath PackagePath;
	Durin::FTopLevelAssetPath AssetPath;
	Durin::FSoftObjectPath ObjectPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/Objects/Test", PackagePath));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
		"/Game/Objects/Test.Test", AssetPath));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
		"/Game/Objects/Test.Test:Root.Component", ObjectPath));
	EXPECT_EQ(PackagePath.ToString(), "/Game/Objects/Test");
	EXPECT_EQ(PackagePath.GetPackageName(), "Test");
	EXPECT_EQ(AssetPath.GetPackagePath(), PackagePath);
	EXPECT_EQ(AssetPath.GetAssetName(), "Test");
	EXPECT_EQ(ObjectPath.GetPackagePath(), PackagePath);
	EXPECT_EQ(ObjectPath.GetAssetPath(), AssetPath);
	ASSERT_EQ(ObjectPath.GetSubobjectNames().size(), 2u);
	EXPECT_EQ(ObjectPath.GetSubobjectNames()[0], "Root");
	EXPECT_EQ(ObjectPath.GetSubobjectNames()[1], "Component");
	EXPECT_EQ(ObjectPath.ToString(), "/Game/Objects/Test.Test:Root.Component");
}

TEST(FPathIdentityContractTests, NumericSuffixesRemainPartOfStructuralNames)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FPackagePath PackagePath;
	Durin::FTopLevelAssetPath AssetPath;
	Durin::FSoftObjectPath ObjectPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/Game/Volumes/Cloud_128", PackagePath));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
		PackagePath, "Texture_64", AssetPath));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
		"/Game/Volumes/Cloud_128.Texture_64", ObjectPath));
	EXPECT_EQ(PackagePath.GetView(), "/Game/Volumes/Cloud_128");
	EXPECT_EQ(PackagePath.GetPackageName(), "Cloud_128");
	EXPECT_EQ(AssetPath.GetAssetName(), "Texture_64");
	EXPECT_EQ(AssetPath.ToString(), "/Game/Volumes/Cloud_128.Texture_64");
	EXPECT_EQ(ObjectPath.ToString(), "/Game/Volumes/Cloud_128.Texture_64");
}

TEST(FPathIdentityContractTests, RejectsAmbiguousNoncanonicalAndBoundedSpellingsAtomically)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FPackagePath PackagePath;
	Durin::FTopLevelAssetPath AssetPath;
	Durin::FSoftObjectPath ObjectPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/Keep", PackagePath));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate("/Game/Keep.Asset", AssetPath));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/Keep.Asset:Child", ObjectPath));
	for (const std::string_view Invalid : {
		"Game/Package", "/Game/", "/Game/A.B", "/Game/A:B",
		"/Game//A", "/Game/../A", "/Unknown/A"})
	{
		EXPECT_FALSE(Durin::FPackagePath::TryCreate(Invalid, PackagePath)) << Invalid;
		EXPECT_EQ(PackagePath.ToString(), "/Game/Keep");
	}
	for (const std::string_view Invalid : {
		"/Game/A", "/Game/A.", "/Game/A.None", "/Game/A.Asset.Child", "/Game/A.Asset:Child"})
	{
		EXPECT_FALSE(Durin::FTopLevelAssetPath::TryCreate(Invalid, AssetPath)) << Invalid;
		EXPECT_EQ(AssetPath.ToString(), "/Game/Keep.Asset");
	}
	for (const std::string_view Invalid : {
		"/Game/A:Child", "/Game/A.None", "/Game/A.Asset:", "/Game/A.Asset:.Child",
		"/Game/A.Asset:Child.", "/Game/A.Asset:Child..Grandchild",
		"/Game/A.Asset:Child:Grandchild"})
	{
		EXPECT_FALSE(Durin::FSoftObjectPath::TryCreate(Invalid, ObjectPath)) << Invalid;
		EXPECT_EQ(ObjectPath.ToString(), "/Game/Keep.Asset:Child");
	}
	const std::string OversizedComponent(
		Durin::MaximumObjectPathComponentBytes + 1, 'a');
	EXPECT_FALSE(Durin::FSoftObjectPath::TryCreate(
		std::format("/Game/A.Asset:{}", OversizedComponent), ObjectPath));
	EXPECT_EQ(ObjectPath.ToString(), "/Game/Keep.Asset:Child");
}

TEST(FPathIdentityContractTests, SoftPathCanIdentifyThePackageItself)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FSoftObjectPath Package;
	Durin::FSoftObjectPath Lower;
	Durin::FSoftObjectPath Asset;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/A", Package));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreateSerializedReference("/Game/a", Lower));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/A.A", Asset));
	EXPECT_TRUE(Package.IsValid());
	EXPECT_TRUE(Package.IsPackage());
	EXPECT_FALSE(Package.IsTopLevelAsset());
	EXPECT_FALSE(Asset.IsPackage());
	EXPECT_TRUE(Package.GetSubobjectNames().empty());
	EXPECT_EQ(Package.ToString(), "/Game/A");
	EXPECT_EQ(Durin::FSoftObjectPath(Asset.GetPackagePath()), Package);
	EXPECT_EQ(Package, Lower);
	EXPECT_NE(Package, Asset);
	EXPECT_EQ(std::hash<Durin::FSoftObjectPath>{}(Package), std::hash<Durin::FSoftObjectPath>{}(Lower));
}

TEST(FPathIdentityContractTests, EqualityHashingAndOrderingAreCaseInsensitiveAndDeterministic)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FSoftObjectPath Upper;
	Durin::FSoftObjectPath Lower;
	Durin::FSoftObjectPath Nested;
	Durin::FSoftObjectPath NestedLower;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/A.Asset", Upper));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/a.Asset", Lower));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/A.Asset:Child", Nested));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/a.asset:child", NestedLower));
	EXPECT_EQ(Upper, Lower);
	EXPECT_EQ(Upper.ToString(), "/Game/A.Asset");
	EXPECT_EQ(Lower.ToString(), "/Game/a.Asset");
	EXPECT_EQ(std::hash<Durin::FSoftObjectPath>{}(Upper), std::hash<Durin::FSoftObjectPath>{}(Lower));
	EXPECT_EQ((std::unordered_set<Durin::FSoftObjectPath>{Upper, Lower}).size(), 1u);
	EXPECT_EQ(Nested, NestedLower);
	EXPECT_EQ(std::hash<Durin::FSoftObjectPath>{}(Nested),
		std::hash<Durin::FSoftObjectPath>{}(NestedLower));
	std::vector Paths{Lower, Nested, Upper};
	std::ranges::sort(Paths);
	EXPECT_EQ(Paths, (std::vector{Lower, Upper, Nested}));
}

TEST(FPathIdentityContractTests, NullAndInternedNameBoundsAreStrictAndAtomic)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Durin::FPackagePath Package;
	Durin::FTopLevelAssetPath Asset;
	Durin::FSoftObjectPath Object;
	EXPECT_FALSE(Package.IsValid());
	EXPECT_FALSE(Asset.IsValid());
	EXPECT_FALSE(Object.IsValid());
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/Keep", Package));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate("/Game/Keep.Asset", Asset));
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/Keep.Asset", Object));
	const std::string OversizedPackage = "/Game/" + std::string(Durin::FName::MaxSize, 'p');
	const std::string OversizedAsset(Durin::FName::MaxSize, 'a');
	EXPECT_FALSE(Durin::FPackagePath::TryCreate(OversizedPackage, Package));
	EXPECT_FALSE(Durin::FTopLevelAssetPath::TryCreate(Package, OversizedAsset, Asset));
	EXPECT_EQ(Package.ToString(), "/Game/Keep");
	EXPECT_EQ(Asset.ToString(), "/Game/Keep.Asset");
	EXPECT_EQ(Object.ToString(), "/Game/Keep.Asset");
	static_assert(sizeof(Durin::FPackagePath) == sizeof(Durin::FName));
	static_assert(sizeof(Durin::FTopLevelAssetPath) == sizeof(Durin::FName) * 2);
}

TEST(FPackageLinkerContractTests, PackageIndicesValidateBoundariesAndRoundTrip)
{
	Package::FPackageIndex Index;
	EXPECT_TRUE(Package::FPackageIndex::TryFromRaw(0, Index));
	EXPECT_TRUE(Index.IsNull());
	EXPECT_TRUE(Package::FPackageIndex::TryFromRaw(1, Index));
	EXPECT_TRUE(Index.IsExport());
	EXPECT_EQ(Index.GetTableIndex(), 0u);
	EXPECT_EQ(Index.ToRaw(), 1);
	EXPECT_TRUE(Package::FPackageIndex::TryFromRaw(-1, Index));
	EXPECT_TRUE(Index.IsImport());
	EXPECT_EQ(Index.GetTableIndex(), 0u);
	EXPECT_EQ(Index.ToRaw(), -1);
	EXPECT_TRUE(Package::FPackageIndex::TryFromRaw(std::numeric_limits<int32>::max(), Index));
	EXPECT_EQ(Index.ToRaw(), std::numeric_limits<int32>::max());
	EXPECT_TRUE(Package::FPackageIndex::TryFromRaw(-int64(std::numeric_limits<int32>::max()), Index));
	EXPECT_EQ(Index.ToRaw(), -int64(std::numeric_limits<int32>::max()));
	EXPECT_FALSE(Package::FPackageIndex::TryFromRaw(int64(std::numeric_limits<int32>::max()) + 1, Index));
	EXPECT_FALSE(Package::FPackageIndex::TryFromRaw(-int64(std::numeric_limits<int32>::max()) - 1, Index));
	EXPECT_FALSE(Package::FPackageIndex::TryImport(std::numeric_limits<int32>::max(), Index));
	EXPECT_FALSE(Package::FPackageIndex::TryExport(std::numeric_limits<int32>::max(), Index));
}

TEST(FPackageLinkerContractTests, StructuralTypesCompareDeterministically)
{
	const auto I32 = FPropertyTypeName::TryIntern(EValueKind::I32);
	const auto String = FPropertyTypeName::TryIntern(EValueKind::String);
	const auto Array = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{I32});
	const auto Map = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{String, Array});
	EXPECT_EQ(Map, Map);
	EXPECT_NE(Map, Array);
	std::vector Values{Map, I32, String, Array};
	std::ranges::sort(Values);
	EXPECT_TRUE(std::ranges::is_sorted(Values));
}

TEST(FPackageLinkerContractTests, CheckedTablesResolvePathsAndRejectInvalidTopology)
{
	auto Fixture = PathMountFixture();
	ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	Package::FPackageIndex Root;
	Package::FPackageIndex Child;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(0, Root));
	ASSERT_TRUE(Package::FPackageIndex::TryExport(1, Child));
	Package::FLinkerTables Tables;
	Tables.Names = {"Root", "Child"};
	Tables.Exports = {
		{.ObjectName = "Root", .ClassName = "Example::Root"},
		{.ObjectName = "Child", .ClassName = "Example::Child", .Outer = Root},
	};
	std::string_view Name;
	EXPECT_TRUE(Tables.TryGetName(1, Name));
	EXPECT_EQ(Name, "Root");
	EXPECT_FALSE(Tables.TryGetName(0, Name));
	std::string Path = "sentinel";
	EXPECT_TRUE(Tables.TryResolvePath(Child, Path));
	EXPECT_EQ(Path, "Root/Child");
	Package::FPackageIndex Import;
	ASSERT_TRUE(Package::FPackageIndex::TryImport(0, Import));
	Durin::FSoftObjectPath ExternalPath;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/External.External", ExternalPath));
	Tables.Imports = {{.ObjectPath = ExternalPath}};
	EXPECT_TRUE(Tables.TryResolvePath(Import, Path));
	EXPECT_EQ(Path, "/Game/External.External");
	Tables.Exports.front().Outer = Child;
	const auto Cycle = Tables.TryResolvePath(Child, Path);
	EXPECT_FALSE(Cycle);
	EXPECT_EQ(Cycle.error().Code, Package::ELinkerError::OuterCycle);
	EXPECT_EQ(Cycle.error().RequestedIndex, Child);
	EXPECT_EQ(Cycle.error().FailedIndex, Child);
	EXPECT_EQ(Path, "/Game/External.External");
}

TEST(FPackageLinkerContractTests, CanonicalScalarTokensFreezeOrderingAndFloatNormalization)
{
	EXPECT_EQ(Token(EValueKind::I8, {.Signed = -128}), Bytes({2, 0x00}));
	EXPECT_EQ(Token(EValueKind::I8, {.Signed = 127}), Bytes({2, 0xff}));
	EXPECT_EQ(Token(EValueKind::I16, {.Signed = -32768}), Bytes({3, 0x00, 0x00}));
	EXPECT_EQ(Token(EValueKind::I16, {.Signed = 32767}), Bytes({3, 0xff, 0xff}));
	EXPECT_EQ(Token(EValueKind::I32, {.Signed = std::numeric_limits<int32>::min()}),
		Bytes({4, 0x00, 0x00, 0x00, 0x00}));
	EXPECT_EQ(Token(EValueKind::I32, {.Signed = std::numeric_limits<int32>::max()}),
		Bytes({4, 0xff, 0xff, 0xff, 0xff}));
	EXPECT_EQ(Token(EValueKind::I64, {.Signed = std::numeric_limits<int64>::min()}),
		Bytes({5, 0, 0, 0, 0, 0, 0, 0, 0}));
	EXPECT_EQ(Token(EValueKind::I64, {.Signed = std::numeric_limits<int64>::max()}),
		Bytes({5, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}));
	EXPECT_EQ(Token(EValueKind::U16, {.Unsigned = 0x1234}), Bytes({7, 0x12, 0x34}));
	EXPECT_EQ(Token(EValueKind::F32, {.FloatingBits = 0x00000000}),
		Bytes({10, 0x80, 0x00, 0x00, 0x00}));
	EXPECT_EQ(Token(EValueKind::F32, {.FloatingBits = 0x80000000}),
		Bytes({10, 0x80, 0x00, 0x00, 0x00}));
	EXPECT_EQ(Token(EValueKind::F32, {.FloatingBits = 0x7fc01234}),
		Bytes({10, 0xff, 0xc0, 0x12, 0x34}));
	EXPECT_EQ(Token(EValueKind::F32, {.FloatingBits = 0xffc01234}),
		Bytes({10, 0x00, 0x3f, 0xed, 0xcb}));
	EXPECT_EQ(Token(EValueKind::F64, {.FloatingBits = 0x8000000000000000ull}),
		Bytes({11, 0x80, 0, 0, 0, 0, 0, 0, 0}));
}

TEST(FPackageLinkerContractTests, CanonicalNamesGuidsEnumsAndStructsHaveExactFraming)
{
	EXPECT_EQ(Token(EValueKind::Name, {.Text = "A", .NameNumber = 2}),
		Bytes({18, 0, 0, 0, 0, 0, 0, 0, 1, 'A', 0, 0, 0, 2}));
	EXPECT_EQ(Token(EValueKind::Guid, {.Guid = {1, 2, 3, 4}}),
		Bytes({19, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4}));

	const auto Enum = FPropertyTypeName::TryIntern(EValueKind::Enum, "Example::Mode", static_cast<uint64>(EValueKind::I16));
	Durin::FByteBuffer EnumToken;
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Enum, {.Signed = -1}, EnumToken));
	EXPECT_EQ(EnumToken, Bytes({13, 0x7f, 0xff}));

	const auto Struct = FPropertyTypeName::TryIntern(EValueKind::Struct, "Example::Key");
	Package::FSerializedValue StructValue;
	StructValue.Properties = {
		{.DeclaringType = "Example::Key", .FieldName = "Number", .Type = FPropertyTypeName::TryIntern(EValueKind::I8), .Value = {.Signed = 0}},
		{.DeclaringType = "Example::Key", .FieldName = "Enabled", .Type = FPropertyTypeName::TryIntern(EValueKind::Bool), .Value = {.Bool = true}}};
	Durin::FByteBuffer StructToken;
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Struct, StructValue, StructToken));
	EXPECT_EQ(StructToken, Bytes({
		17,
		0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
		0, 0, 0, 1, 0, 0, 0, 0, 2, 0x80,
	}));

	const auto Intrinsic = FPropertyTypeName::TryIntern(EValueKind::Intrinsic, {}, 1);
	Package::FSerializedValue IntrinsicValue;
	IntrinsicValue.ComponentBits = {std::bit_cast<uint64>(1.0), std::bit_cast<uint64>(-0.0)};
	Durin::FByteBuffer IntrinsicToken;
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Intrinsic, IntrinsicValue, IntrinsicToken));
	EXPECT_EQ(IntrinsicToken, Bytes({
		17,
		0, 0, 0, 0, 0, 0, 0, 0, 11, 0xbf, 0xf0, 0, 0, 0, 0, 0, 0,
		0, 0, 0, 1, 0, 0, 0, 0, 11, 0x80, 0, 0, 0, 0, 0, 0, 0,
	}));
}

TEST(FPackageLinkerContractTests, CanonicalEnumStorageWidthsRemainExact)
{
	using EKind = Package::EValueKind;
	for (const auto [Storage, Value, Expected] : {
		std::tuple{EKind::I8, int64(-1), Bytes({13, 0x7f})},
		std::tuple{EKind::I16, int64(-1), Bytes({13, 0x7f, 0xff})},
		std::tuple{EKind::I32, int64(-1), Bytes({13, 0x7f, 0xff, 0xff, 0xff})},
		std::tuple{EKind::I64, int64(-1), Bytes({13, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff})},
	})
	{
		const auto Type = FPropertyTypeName::TryIntern(EKind::Enum, "Example::Key", static_cast<uint64>(Storage));
		Durin::FByteBuffer Actual;
		ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Type, {.Signed = Value}, Actual));
		EXPECT_EQ(Actual, Expected);
	}
	for (const auto [Storage, Value, Expected] : {
		std::tuple{EKind::U8, uint64(0xff), Bytes({13, 0xff})},
		std::tuple{EKind::U16, uint64(0xffff), Bytes({13, 0xff, 0xff})},
		std::tuple{EKind::U32, uint64(0xffffffffu), Bytes({13, 0xff, 0xff, 0xff, 0xff})},
		std::tuple{EKind::U64, std::numeric_limits<uint64>::max(), Bytes({13, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff})},
	})
	{
		const auto Type = FPropertyTypeName::TryIntern(EKind::Enum, "Example::Key", static_cast<uint64>(Storage));
		Durin::FByteBuffer Actual;
		ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Type, {.Unsigned = Value}, Actual));
		EXPECT_EQ(Actual, Expected);
	}
}

TEST(FPackageLinkerContractTests, CanonicalTokenFailureIsAtomic)
{
	Durin::FByteBuffer TokenBytes = Bytes({0xaa});
	const auto Result = Package::BuildCanonicalMapKeyToken(
		FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{FPropertyTypeName::TryIntern(EValueKind::U8)}), {}, TokenBytes);
	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, Package::ECanonicalMapKeyError::UnsupportedType);
	EXPECT_EQ(Result.error().Kind, EValueKind::Array);
	EXPECT_EQ(TokenBytes, Bytes({0xaa}));
	EXPECT_TRUE(Result.error().ValueRoute.empty());
}

TEST(FPackageLinkerContractTests, LinkerErrorsRetainRequestedAndFailedIndices)
{
	Package::FLinkerTables Tables;
	Package::FPackageIndex Root, MissingExport, MissingImport;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(0, Root));
	ASSERT_TRUE(Package::FPackageIndex::TryExport(3, MissingExport));
	ASSERT_TRUE(Package::FPackageIndex::TryImport(4, MissingImport));
	Tables.Exports = {{.ObjectName = "Root", .Outer = MissingExport}};
	std::string Path = "sentinel";
	const auto ExportFailure = Tables.TryResolvePath(Root, Path);
	ASSERT_FALSE(ExportFailure);
	EXPECT_EQ(ExportFailure.error().Code, Package::ELinkerError::ExportIndexOutOfRange);
	EXPECT_EQ(ExportFailure.error().RequestedIndex, Root);
	EXPECT_EQ(ExportFailure.error().FailedIndex, MissingExport);
	EXPECT_EQ(ExportFailure.error().TableSize, 1u);
	EXPECT_EQ(Path, "sentinel");

	Tables.Exports.front().Outer = MissingImport;
	const auto ImportFailure = Tables.TryResolvePath(Root, Path);
	ASSERT_FALSE(ImportFailure);
	EXPECT_EQ(ImportFailure.error().Code, Package::ELinkerError::ImportIndexOutOfRange);
	EXPECT_EQ(ImportFailure.error().RequestedIndex, Root);
	EXPECT_EQ(ImportFailure.error().FailedIndex, MissingImport);
	EXPECT_EQ(ImportFailure.error().TableSize, 0u);
	EXPECT_EQ(Path, "sentinel");

	Tables.Exports.front().Outer = Package::FPackageIndex::Null();
	const auto Success = Tables.TryResolvePath(Root, Path);
	EXPECT_TRUE(Success.has_value());
	EXPECT_EQ(Path, "Root");
	EXPECT_TRUE(Tables.TryResolvePath(Package::FPackageIndex::Null(), Path));
	EXPECT_TRUE(Path.empty());
	// Previously returned failures own their context and survive table changes.
	EXPECT_EQ(ExportFailure.error().FailedIndex, MissingExport);
}

TEST(FPackageLinkerContractTests, CanonicalErrorsRetainNestedRouteAndValue)
{
	using K = Package::EValueKind;
	using E = Package::ECanonicalMapKeyError;
	const auto Type = FPropertyTypeName::TryIntern(K::Struct, "Example::Key");
	Package::FSerializedValue Value;
	Value.Properties = {
		{.DeclaringType = "Example::Key", .FieldName = "Enabled", .Type = FPropertyTypeName::TryIntern(K::Bool), .Value = {.Bool = true}},
		{.DeclaringType = "Example::Key", .FieldName = "Numbers",
			.Type = FPropertyTypeName::TryIntern(K::FixedArray, {}, 2, std::array{FPropertyTypeName::TryIntern(K::I8)}),
			.Value = {.Bytes = Bytes({0, 0x80})}}};
	Durin::FByteBuffer Output;
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(Type, Value, Output));
	const auto Original = Output;
	Value.Properties[1].Value.Bytes.pop_back();
	const auto Shape = Package::BuildCanonicalMapKeyToken(Type, Value, Output);
	ASSERT_FALSE(Shape);
	EXPECT_EQ(Shape.error().Code, E::FixedArrayShape);
	EXPECT_EQ(Shape.error().ValueRoute, (std::vector<size_t>{1}));
	EXPECT_EQ(Shape.error().ActualCount, 1u);
	EXPECT_EQ(Shape.error().ExpectedCount, 2u);
	EXPECT_EQ(Output, Original);

	Value.Properties[1].Type = FPropertyTypeName::TryIntern(K::I8);
	Value.Properties[1].Value = {.Signed = 128};
	const auto Result = Package::BuildCanonicalMapKeyToken(Type, Value, Output);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.error().Code, E::SignedOutOfRange);
	EXPECT_EQ(Result.error().SignedValue, 128);
	EXPECT_EQ(Result.error().ValueRoute, (std::vector<size_t>{1}));
	EXPECT_EQ(Output, Original);
}

TEST(FPackageLinkerContractTests, CanonicalErrorsClassifyScalarAndLayoutFailures)
{
	using K = Package::EValueKind;
	using E = Package::ECanonicalMapKeyError;
	struct FCase { Package::FPropertyTypeName Type; Package::FSerializedValue Value; E Code; };
	const std::array Cases{
		FCase{FPropertyTypeName::TryIntern(K::U8), {.Unsigned = 256}, E::UnsignedOutOfRange},
		FCase{FPropertyTypeName::TryIntern(K::Byte), {.Unsigned = 256}, E::ByteOutOfRange},
		FCase{FPropertyTypeName::TryIntern(K::Enum, "Example::Key", uint64(K::I8)), {.Signed = -129}, E::EnumOutOfRange},
		FCase{FPropertyTypeName::TryIntern(K::Enum, "Example::Key", uint64(K::U8)), {.Unsigned = 256}, E::EnumOutOfRange},
		FCase{FPropertyTypeName::TryIntern(K::Intrinsic, {}, 5), {}, E::TransformComponentCount},
		FCase{FPropertyTypeName::TryIntern(K::Intrinsic, {}, 2), {}, E::IntrinsicLayout},
	};
	for (const auto& Case : Cases)
	{
		Durin::FByteBuffer Output = Bytes({0xaa});
		const auto Result = Package::BuildCanonicalMapKeyToken(Case.Type, Case.Value, Output);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, Case.Code);
		EXPECT_EQ(Result.error().Kind, Case.Type.GetKind());
		EXPECT_EQ(Result.error().TypeParameter, Case.Type.GetNumericParameter());
		EXPECT_EQ(Result.error().SignedValue, Case.Value.Signed);
		EXPECT_EQ(Result.error().UnsignedValue, Case.Value.Unsigned);
		EXPECT_EQ(Output, Bytes({0xaa}));
	}
	Durin::FByteBuffer Output;
	const auto Success = Package::BuildCanonicalMapKeyToken(FPropertyTypeName::TryIntern(K::Bool), {}, Output);
	EXPECT_TRUE(Success.has_value());
}

TEST(FPackageLinkerContractTests, TypedErrorFormattingIsAnExplicitBoundary)
{
	EXPECT_TRUE(Package::ToString(Package::FLinkerError{}).empty());
	EXPECT_TRUE(Package::ToString(Package::FCanonicalMapKeyError{}).empty());
	EXPECT_EQ(Package::ToString(Package::FLinkerError{.Code = Package::ELinkerError::OuterCycle}),
		"Package Outer topology contains a cycle.");
	EXPECT_EQ(Package::ToString(Package::FCanonicalMapKeyError{.Code = Package::ECanonicalMapKeyError::UnsupportedType}),
		"CanonicalMapKeyUnsupported: value type is not canonicalizable.");
}

TEST(FPackageLinkerContractTests, LiveReflectedAndDetachedValuesShareCanonicalBytes)
{
	int32 Integer = -7;
	Durin::FNumericProperty IntegerProperty(
		Durin::FFieldVariant(), Durin::FName("Integer"), Durin::EObjectFlags::NoFlags,
		Durin::EPropertyFlags::None, 1, 0, sizeof(Integer),
		Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
	Durin::FByteBuffer Live;
	Durin::FByteBuffer Detached;
	ASSERT_TRUE(Durin::BuildCanonicalMapKeyToken(
		&IntegerProperty, &Integer, 0, Live));
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(
		FPropertyTypeName::TryIntern(EValueKind::I32), {.Signed = Integer}, Detached));
	EXPECT_EQ(Live, Detached);

	std::string Text = "shared";
	Durin::FStringProperty StringProperty(
		Durin::FFieldVariant(), Durin::FName("Text"), Durin::EObjectFlags::NoFlags,
		Durin::EPropertyFlags::None, 1, 0, sizeof(Text),
		Durin::DurinCodeGen::EPropertyGenFlags::String, nullptr);
	ASSERT_TRUE(Durin::BuildCanonicalMapKeyToken(
		&StringProperty, &Text, 0, Live));
	ASSERT_TRUE(Package::BuildCanonicalMapKeyToken(
		FPropertyTypeName::TryIntern(EValueKind::String), {.Text = Text}, Detached));
	EXPECT_EQ(Live, Detached);
}

TEST(FPackageLinkerContractTests, LiveMapKeyErrorsOwnContextAndPreserveOutput)
{
	using namespace Durin;
	FByteBuffer Output = Bytes({0xaa});
	const auto Original = Output;
	int32 Value = 7;
	std::expected<void, FReflectedMapKeyError> Saved;
	{
		FNumericProperty Property(FFieldVariant(), FName("TemporaryKey"), EObjectFlags::NoFlags,
			EPropertyFlags::None, 1, 0, sizeof(Value), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
		Saved = BuildCanonicalMapKeyToken(&Property, &Value, 3, Output);
		ASSERT_FALSE(Saved);
		EXPECT_EQ(Saved.error().Code, EReflectedMapKeyError::InvalidArrayIndex);
		EXPECT_EQ(Saved.error().Kind, DurinCodeGen::EPropertyGenFlags::Int32);
		EXPECT_EQ(Saved.error().ArrayIndex, 3u);
		EXPECT_EQ(Saved.error().ArrayDim, 1u);
		EXPECT_EQ(Output, Original);
		const auto MissingValue = BuildCanonicalMapKeyToken(&Property, nullptr, 0, Output);
		EXPECT_EQ(MissingValue.error().Code, EReflectedMapKeyError::NullContainer);
		EXPECT_EQ(Output, Original);
		ASSERT_TRUE(BuildCanonicalMapKeyToken(&Property, &Value, 0, Output));
		EXPECT_NE(Output, Original);
	}
	EXPECT_EQ(Saved.error().PropertyName, "TemporaryKey");
	ASSERT_EQ(Saved.error().Route.size(), 1u);
	EXPECT_EQ(Saved.error().Route.front().PropertyName, "TemporaryKey");
	EXPECT_EQ(Saved.error().Route.front().ArrayIndex, 3u);
	EXPECT_EQ(ValidateCanonicalMapKeyProperty(nullptr).error().Code, EReflectedMapKeyError::NullProperty);
	const auto Published = Output;
	EXPECT_EQ(BuildCanonicalMapKeyToken(nullptr, &Value, 0, Output).error().Code,
		EReflectedMapKeyError::NullProperty);
	EXPECT_EQ(Output, Published);
}

TEST(FPackageLinkerContractTests, LiveMapKeyErrorsClassifyUnsupportedDescriptors)
{
	using namespace Durin;
	FByteBuffer Output = Bytes({0xbb});
	const auto Original = Output;
	uint64 Value = 0;
	FEnumProperty Enum(FFieldVariant(), FName("UnknownEnum"), EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(Value), DurinCodeGen::EPropertyGenFlags::Enum, nullptr, nullptr);
	EXPECT_EQ(ValidateCanonicalMapKeyProperty(&Enum).error().Code, EReflectedMapKeyError::UnknownEnumStorage);
	EXPECT_EQ(BuildCanonicalMapKeyToken(&Enum, &Value, 0, Output).error().Code,
		EReflectedMapKeyError::UnknownEnumStorage);
	EXPECT_EQ(Output, Original);
	DStruct Incomplete(EC_StaticConstructor, FName("Tests::IncompleteMapKey"), FName("IncompleteMapKey"),
		sizeof(Value), alignof(uint64), EObjectFlags::Transient);
	FStructProperty Struct(FFieldVariant(), FName("IncompleteStruct"), EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, &Incomplete);
	EXPECT_EQ(ValidateCanonicalMapKeyProperty(&Struct).error().Code, EReflectedMapKeyError::IncompleteStructEquality);
	EXPECT_EQ(BuildCanonicalMapKeyToken(&Struct, &Value, 0, Output).error().Code,
		EReflectedMapKeyError::IncompleteStructEquality);
	EXPECT_EQ(Output, Original);
	FNumericProperty Unsupported(FFieldVariant(), FName("Unsupported"), EObjectFlags::NoFlags,
		EPropertyFlags::None, 1, 0, sizeof(Value), DurinCodeGen::EPropertyGenFlags::None, nullptr);
	EXPECT_EQ(ValidateCanonicalMapKeyProperty(&Unsupported).error().Code, EReflectedMapKeyError::UnsupportedKind);
	EXPECT_EQ(BuildCanonicalMapKeyToken(&Unsupported, &Value, 0, Output).error().Code,
		EReflectedMapKeyError::UnsupportedKind);
	EXPECT_EQ(Output, Original);
}

TEST(FPackageLinkerContractTests, LiveMapKeyErrorsRetainNestedRoutes)
{
	using namespace Durin;
	std::expected<void, FReflectedMapKeyError> Built;
	std::expected<void, FReflectedMapKeyError> Validated;
	{
		FDStructOps Ops;
		Ops.Flags = EDStructOpsFlags::AuthoredFieldsComplete;
		DStruct Descriptor(EC_StaticConstructor, FName("Tests::NestedMapKey"), FName("NestedMapKey"),
			sizeof(uint64), alignof(uint64), EObjectFlags::Transient);
		Descriptor.InitializeOps(&Ops);
		FEnumProperty Field(FFieldVariant(&Descriptor), FName("UnknownEnum"), EObjectFlags::NoFlags,
			EPropertyFlags::None, 1, 0, sizeof(uint64), DurinCodeGen::EPropertyGenFlags::Enum, nullptr, nullptr);
		Descriptor.SetChildProperties(&Field);
		FStructProperty Root(FFieldVariant(), FName("Root"), EObjectFlags::NoFlags,
			EPropertyFlags::None, 2, 0, &Descriptor);
		std::array<uint64, 2> Values{};
		FByteBuffer Output = Bytes({0xcc});
		Built = BuildCanonicalMapKeyToken(&Root, Values.data(), 1, Output);
		Validated = ValidateCanonicalMapKeyProperty(&Root);
		EXPECT_EQ(Output, Bytes({0xcc}));
	}
	for (const auto* Result : {&Built, &Validated})
	{
		ASSERT_FALSE(*Result);
		EXPECT_EQ(Result->error().Code, EReflectedMapKeyError::UnknownEnumStorage);
		EXPECT_EQ(Result->error().PropertyName, "UnknownEnum");
		ASSERT_EQ(Result->error().Route.size(), 2u);
		EXPECT_EQ(Result->error().Route[0].PropertyName, "Root");
		EXPECT_EQ(Result->error().Route[1].PropertyName, "UnknownEnum");
		EXPECT_EQ(Result->error().Route[1].ArrayIndex, 0u);
	}
	EXPECT_EQ(Built.error().Route[0].ArrayIndex, 1u);
	EXPECT_EQ(Validated.error().Route[0].ArrayIndex, 0u);
}

TEST(FPackageIdTests, UsesLogicalPathsBeforePluginMountAndAcrossNamePools)
{
	using namespace Durin;
	auto Mounts = PathMountFixture();
	FPackagePath A, B, Other;
	EXPECT_FALSE(A.GetPackageId().IsValid());
	ASSERT_TRUE(FPackagePath::TryCreateSerializedReference("/Plugins/Wood/Brick_12", Other));
	EXPECT_EQ(Other.GetPackageId().Value(), 0x32a3e3ba3123a880ull);
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Brick_12", A));
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/BRICK_12", B));
	EXPECT_EQ(A, B);
	EXPECT_EQ(A.GetPackageId(), B.GetPackageId());
	EXPECT_EQ(A.GetPackageId().Value(), 0x9df7fdb9f5c2f910ull);
	EXPECT_NE(A.GetPackageId(), Other.GetPackageId());
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Renamed", Other));
	EXPECT_NE(A.GetPackageId(), Other.GetPackageId());
}

TEST(FPackageIdTests, ConflictsCannotReplaceAnActiveExecutionDuringNestedFlush)
{
	using namespace Durin;
	struct FPayload
	{
		int32 Priority = 0;
		void PinResident(const FPackagePath&) {}
		void RaisePriority(int32 Value, bool) { Priority = Value; }
	};
	struct FLoader : TAsyncPackageLoader<FPayload>
	{
		using TAsyncPackageLoader<FPayload>::FindOrInsert;
	};
	FLoader Loader;
	FPackagePath A, B;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/A", A));
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/B", B));
	auto Root = Loader.Attach(1, A, 0);
	ASSERT_TRUE(Root);
	EXPECT_FALSE(Loader.FindOrInsert(B, {}));
	auto Conflict = Loader.FindOrInsert(B, A.GetPackageId());
	ASSERT_FALSE(Conflict);
	EXPECT_NE(Conflict.error().ToString().find(A.GetView()), std::string::npos);
	EXPECT_NE(Conflict.error().ToString().find(B.GetView()), std::string::npos);
	ASSERT_TRUE(Loader.Attach(2, B, 0));
	EXPECT_TRUE(Loader.Flush(1, [&] {
		EXPECT_TRUE(Loader.Flush(2, [&] {
			for (uint64 Id = 3; Id < 256; ++Id)
			{
				FPackagePath Path;
				EXPECT_TRUE(FPackagePath::TryCreateProjectContent("/Game/P" + std::to_string(Id), Path));
				EXPECT_TRUE(Loader.Attach(Id, Path, 0));
			}
			Loader.GetRoot(2).State = FLoader::EState::Published;
			return true;
		}));
		Loader.GetRoot(1).State = FLoader::EState::Published;
		return true;
	}));
	EXPECT_EQ(*Root, &Loader.GetRoot(1));
	EXPECT_EQ(Loader.GetRoot(1).Path, A);
}
