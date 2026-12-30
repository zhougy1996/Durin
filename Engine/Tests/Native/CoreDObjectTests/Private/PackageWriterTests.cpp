#include "DObject/PackageFormat.h"
#include "DObject/PackageLoadImage.h"
#include "DObject/PackageContainer.h"
#include "DObject/PackageFileSummary.h"
#include "Hash/XxHash.h"
#include "Serialization/BinaryFormat.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/PackageFilePath.h"

#include <gtest/gtest.h>

namespace
{
	namespace Package = Durin::ObjectPackage;
	using Package::FPropertyTypeName;
	using Package::EValueKind;

	auto EnsurePathMount() -> void
	{
		static const std::array Definitions{Durin::FMountPoint{
			.VirtualRoot = "/Game/",
			.Owner = Durin::EMountOwner::Test,
			.Root = std::filesystem::current_path(),
		}};
		static Durin::Testing::FScopedMountRegistryFixture Fixture(Definitions);
		ASSERT_TRUE(Fixture.IsValid()) << Fixture.GetError();
	}

	auto Bytes(std::initializer_list<uint8> Values) -> Durin::FByteBuffer
	{
		Durin::FByteBuffer Result;
		for (uint8 Value : Values) Result.push_back(static_cast<std::byte>(Value));
		return Result;
	}

	auto ObjectPath(std::string_view Value) -> Durin::FSoftObjectPath
	{
		EnsurePathMount();
		Durin::FSoftObjectPath Result;
		EXPECT_TRUE(Durin::FSoftObjectPath::TryCreate(Value, Result));
		return Result;
	}

	auto PackagePath(std::string_view Value) -> Durin::FPackagePath
	{
		EnsurePathMount();
		Durin::FPackagePath Result;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Result));
		return Result;
	}

	auto MakeFixture(bool bShuffled = false) -> Package::FLinkerTables
	{
		EnsurePathMount();
		const auto I32 = FPropertyTypeName::TryIntern(EValueKind::I32);
		const auto String = FPropertyTypeName::TryIntern(EValueKind::String);
		const auto U32 = FPropertyTypeName::TryIntern(EValueKind::U32);
		const auto Map = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{String, U32});
		const auto Bulk = FPropertyTypeName::TryIntern(EValueKind::BulkData);

		Package::FLinkerTables Linker;
		Linker.Metadata.SearchableNames = {"SearchB", "SearchA"};
		Linker.Metadata.CustomVersions = {
			{.Guid = Durin::FGuid{4, 3, 2, 1}, .Version = 7}};

		Package::FSerializedValue Labels;
		Labels.Elements = bShuffled
			? std::vector<Package::FSerializedValue>{{.Text = "z"}, {.Unsigned = 9}, {.Text = "a"}, {.Unsigned = 1}}
			: std::vector<Package::FSerializedValue>{{.Text = "a"}, {.Unsigned = 1}, {.Text = "z"}, {.Unsigned = 9}};
		Package::FSerializedValue Inline;
		Inline.Bytes = Bytes({0x10, 0x20, 0x30});
		Inline.BulkElementSize = 1;
		Inline.BulkAlignment = 8;
		Inline.BulkStorage = Package::EBulkStorageKind::Inline;
		Package::FSerializedValue External;
		External.Bytes = Bytes({0xaa, 0xbb, 0xcc, 0xdd});
		External.BulkElementSize = 2;
		External.BulkAlignment = 16;
		External.BulkStorage = Package::EBulkStorageKind::External;

		Package::FPackageExport Export{
			.ObjectName = "WriterFixture",
			.ClassName = "Example::WriterAsset",
			.Properties = {
				{.DeclaringType = "Example::WriterAsset", .FieldName = "Count", .Type = I32,
					.Provenance = Package::EPropertyProvenance::Explicit, .Value = {.Signed = -17}},
				{.DeclaringType = "Example::WriterAsset", .FieldName = "External", .Type = Bulk,
					.Provenance = Package::EPropertyProvenance::Forced, .Value = External},
				{.DeclaringType = "Example::WriterAsset", .FieldName = "Inline", .Type = Bulk,
					.Value = Inline},
				{.DeclaringType = "Example::WriterAsset", .FieldName = "Labels", .Type = Map,
					.Value = Labels},
			}};
		if (bShuffled) std::ranges::reverse(Export.Properties);
		Linker.Exports = {std::move(Export)};
		Durin::FPackagePath PackagePath;
		Durin::FTopLevelAssetPath AssetPath;
		Package::FPackageIndex Root;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate("/Game/WriterFixture", PackagePath));
		EXPECT_TRUE(Durin::FTopLevelAssetPath::TryCreate(PackagePath, "WriterFixture", AssetPath));
		EXPECT_TRUE(Package::FPackageIndex::TryExport(0, Root));
		Linker.Metadata.PackagePath = PackagePath;
		Linker.Metadata.TopLevelAssets = {{Root, AssetPath, "Example::WriterAsset"}};
		for (std::string_view Value : {"/Game/HardB", "/Game/HardA"})
		{
			Durin::FPackagePath Dependency;
			EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Dependency));
			Linker.Metadata.HardPackageDependencies.push_back(Dependency);
		}
		Durin::FPackagePath SoftDependency;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate("/Game/SoftA", SoftDependency));
		Linker.Metadata.SoftPackageDependencies = {SoftDependency};
		return Linker;
	}

	auto MakeAllKindsFixture(uint32 FloatNanBits = 0x7fc00001u) -> Package::FLinkerTables
	{
		EnsurePathMount();
		Package::FLinkerTables Linker;
		Package::FPackageIndex Self;
		Package::FPackageIndex::TryExport(0, Self);
		Package::FPackageExport Export{.ObjectName = "AllKinds", .ClassName = "Example::AllKinds"};
		auto Add = [&](std::string Name, Package::FPropertyTypeName Type, Package::FSerializedValue Value)
		{
			Export.Properties.push_back({.DeclaringType = "Example::AllKinds", .FieldName = std::move(Name),
				.Type = std::move(Type), .Value = std::move(Value)});
		};

		Add("Bool", FPropertyTypeName::TryIntern(EValueKind::Bool), {.Bool = true});
		Add("I8", FPropertyTypeName::TryIntern(EValueKind::I8), {.Signed = -8});
		Add("I16", FPropertyTypeName::TryIntern(EValueKind::I16), {.Signed = -1600});
		Add("I32", FPropertyTypeName::TryIntern(EValueKind::I32), {.Signed = -32000});
		Add("I64", FPropertyTypeName::TryIntern(EValueKind::I64), {.Signed = -64000});
		Add("U8", FPropertyTypeName::TryIntern(EValueKind::U8), {.Unsigned = 8});
		Add("U16", FPropertyTypeName::TryIntern(EValueKind::U16), {.Unsigned = 1600});
		Add("U32", FPropertyTypeName::TryIntern(EValueKind::U32), {.Unsigned = 32000});
		Add("U64", FPropertyTypeName::TryIntern(EValueKind::U64), {.Unsigned = 64000});
		Add("F32", FPropertyTypeName::TryIntern(EValueKind::F32), {.FloatingBits = FloatNanBits});
		Add("F64", FPropertyTypeName::TryIntern(EValueKind::F64), {.FloatingBits = 0x8000000000000000ull});
		Add("String", FPropertyTypeName::TryIntern(EValueKind::String), {.Text = "hello"});
		Add("Name", FPropertyTypeName::TryIntern(EValueKind::Name), {.Text = "PlainName", .NameNumber = 7});
		Add("Guid", FPropertyTypeName::TryIntern(EValueKind::Guid), {.Guid = Durin::FGuid{1, 2, 3, 4}});
		Add("Enum", FPropertyTypeName::TryIntern(EValueKind::Enum, "Example::Mode", uint64(EValueKind::U8)), {.Unsigned = 2});
		Add("Intrinsic", FPropertyTypeName::TryIntern(EValueKind::Intrinsic, {}, 2),
			{.ComponentBits = {0x3ff0000000000000ull, 0x4000000000000000ull, 0x4008000000000000ull}});
		Add("Struct", FPropertyTypeName::TryIntern(EValueKind::Struct, "Example::Pair"),
			{.Properties = {
				{.DeclaringType = "Example::Pair", .FieldName = "Number",
					.Type = FPropertyTypeName::TryIntern(EValueKind::I32), .Value = {.Signed = 5}},
				{.DeclaringType = "Example::Pair", .FieldName = "Text",
					.Type = FPropertyTypeName::TryIntern(EValueKind::String), .Value = {.Text = "value"}}}});
		Add("Fixed", FPropertyTypeName::TryIntern(EValueKind::FixedArray, {}, 2, std::array{FPropertyTypeName::TryIntern(EValueKind::U16)}),
			{.Bytes = Bytes({1, 0, 2, 0})});
		Add("Array", FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{FPropertyTypeName::TryIntern(EValueKind::String)}),
			{.Elements = {{.Text = "x"}, {.Text = "y"}}});
		Add("Map", FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{FPropertyTypeName::TryIntern(EValueKind::String), FPropertyTypeName::TryIntern(EValueKind::I64)}),
			{.Elements = {{.Text = "b"}, {.Signed = 2}, {.Text = "a"}, {.Signed = 1}}});
		Add("Hard", FPropertyTypeName::TryIntern(EValueKind::HardReference), {.Reference = Self});
		Add("Soft", FPropertyTypeName::TryIntern(EValueKind::SoftReference), {.Text = "/Game/Soft.Target"});
		Add("Byte", FPropertyTypeName::TryIntern(EValueKind::Byte), {.Unsigned = 0xfe});
		Add("Bytes", FPropertyTypeName::TryIntern(EValueKind::Bytes), {.Bytes = Bytes({1, 2, 3, 4})});
		Package::FSerializedValue Bulk;
		Bulk.Bytes = Bytes({9, 8, 7, 6});
		Bulk.BulkElementSize = 1;
		Bulk.BulkAlignment = 4;
		Bulk.BulkStorage = Package::EBulkStorageKind::Inline;
		Add("Bulk", FPropertyTypeName::TryIntern(EValueKind::BulkData), std::move(Bulk));
		Linker.Exports = {std::move(Export)};
		Durin::FPackagePath PackagePath;
		Durin::FTopLevelAssetPath AssetPath;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate("/Game/AllKinds", PackagePath));
		EXPECT_TRUE(Durin::FTopLevelAssetPath::TryCreate(PackagePath, "AllKinds", AssetPath));
		Linker.Metadata.PackagePath = PackagePath;
		Linker.Metadata.TopLevelAssets = {{Self, AssetPath, "Example::AllKinds"}};
		return Linker;
	}

	auto MakeReferenceFixture(bool bShuffled) -> Package::FLinkerTables
	{
		EnsurePathMount();
		const auto Hard = FPropertyTypeName::TryIntern(EValueKind::HardReference);
		Package::FLinkerTables Linker;
		Durin::FSoftObjectPath DepA;
		Durin::FSoftObjectPath DepB;
		// Serialized byte order differs from case-insensitive object path order.
		EXPECT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/depA.depA", DepA));
		EXPECT_TRUE(Durin::FSoftObjectPath::TryCreate("/Game/DepB.DepB", DepB));
		Linker.Imports = bShuffled
			? std::vector<Package::FPackageImport>{{.ObjectPath = DepB}, {.ObjectPath = DepA}}
			: std::vector<Package::FPackageImport>{{.ObjectPath = DepA}, {.ObjectPath = DepB}};
		Package::FPackageIndex Root;
		Package::FPackageIndex Target;
		Package::FPackageIndex::TryImport(bShuffled ? 1 : 0, Target);
		Package::FPackageExport RootExport{
			.ObjectName = "References", .ClassName = "Example::References",
			.Properties = {{.DeclaringType = "Example::References", .FieldName = "Target",
				.Type = Hard, .Value = {.Reference = Target}}}};
		Package::FPackageExport ChildExport{.ObjectName = "Child", .ClassName = "Example::Child"};
		if (bShuffled)
		{
			Package::FPackageIndex::TryExport(1, Root);
			ChildExport.Outer = Root;
			Linker.Exports = {std::move(ChildExport), std::move(RootExport)};
		}
		else
		{
			Package::FPackageIndex::TryExport(0, Root);
			ChildExport.Outer = Root;
			Linker.Exports = {std::move(RootExport), std::move(ChildExport)};
		}
		Durin::FPackagePath PackagePath;
		Durin::FTopLevelAssetPath AssetPath;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate("/Game/References", PackagePath));
		EXPECT_TRUE(Durin::FTopLevelAssetPath::TryCreate(PackagePath, "References", AssetPath));
		Linker.Metadata.PackagePath = PackagePath;
		Linker.Metadata.TopLevelAssets = {{Root, AssetPath, "Example::References"}};
		Linker.Metadata.HardPackageDependencies = {DepB.GetPackagePath(), DepA.GetPackagePath()};
		return Linker;
	}

	template<std::unsigned_integral T>
	auto Read(Durin::FByteView Bytes, uint64 Offset) -> T
	{
		T Result = 0;
		EXPECT_TRUE(Durin::ReadLittleEndianAt(Bytes, Offset, Result));
		return Result;
	}

	template<std::unsigned_integral T>
	auto Write(Durin::FMutableByteView Bytes, uint64 Offset, T Value) -> void
	{
		ASSERT_LE(Offset + sizeof(T), Bytes.size());
		for (size_t Index = 0; Index < sizeof(T); ++Index)
			Bytes[static_cast<size_t>(Offset + Index)] = static_cast<std::byte>(Value >> (Index * 8));
	}

	auto ReadSummary(Durin::FByteView Main) -> Package::FPackageFileSummary
	{
		Package::FPackageFileSummary Summary;
		EXPECT_TRUE(Summary.Read(Main, Main.size()));
		return Summary;
	}

	auto Rehash(Durin::FByteBuffer& Main, Durin::FByteView Bulk) -> void
	{
		auto Summary = ReadSummary(Main);
		// Resign the value range as well for single-export malformed-value tests.
		if (Summary.ExportCount == 1)
		{
			const auto End = Summary.ThumbnailTableOffset ? Summary.ThumbnailTableOffset : Summary.FileSize;
			const auto Hash = Durin::FXxHash128::HashBuffer(Durin::FByteView(Main).subspan(Summary.ValuesOffset, End - Summary.ValuesOffset));
			Write<uint64>(Main, Summary.DependencyOffset - 16, Hash.HashLow);
			Write<uint64>(Main, Summary.DependencyOffset - 8, Hash.HashHigh);
		}
		ASSERT_TRUE(Summary.Finalize(Main, Bulk));
	}
}

TEST(FPackageFormatContractTests, MetadataEstimateTracksRetainedDataIndependentlyOfBulkDirectory)
{
	auto Fixture = MakeAllKindsFixture();
	auto& Fields = Fixture.Exports.front().Properties;
	auto Fixed = std::ranges::find(Fields, "Fixed", &Package::FPropertyTag::FieldName);
	ASSERT_NE(Fixed, Fields.end());
	Fixed->Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0,
		std::array{FPropertyTypeName::TryIntern(EValueKind::U16)});
	uint64 Small = 0;
	uint64 Large = 0;
	Durin::FByteBuffer Main, Bulk;
	Package::FLinkerTables Tables;
	const auto& Path = Fixture.Metadata.PackagePath;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Tables, nullptr, &Small));
	ASSERT_GT(Small, 0u);
	Fixed->Value.Bytes.resize(8192);
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	std::vector<Durin::FPackageBulkDataEntry> Entries;
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Tables, &Entries, &Large));
	ASSERT_FALSE(Entries.empty());
	EXPECT_GT(Large, Small);
	uint64 WithoutEntries = 0;
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Tables, nullptr, &WithoutEntries));
	EXPECT_EQ(WithoutEntries, Large);
	Main.back() ^= std::byte{1};
	const uint64 BeforeFailure = Large;
	EXPECT_FALSE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Tables, nullptr, &Large));
	EXPECT_EQ(Large, BeforeFailure);
}

TEST(FPackageFormatContractTests, BulkDirectoryFollowsNestedWireOrderAndPublishesOnlyOnSuccess)
{
	auto Fixture = MakeFixture();
	auto& Field = Fixture.Exports.front().Properties[1];
	Field.Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{Field.Type});
	const auto Element = Field.Value;
	Field.Value = {.Elements = {Element, Element}};
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto& Path = Fixture.Metadata.PackagePath;
	Package::FLinkerTables Tables;
	std::vector<Durin::FPackageBulkDataEntry> Entries;
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Tables, &Entries));
	ASSERT_EQ(Entries.size(), 3u);
	for (size_t Index = 0; Index < Entries.size(); ++Index)
		EXPECT_EQ(Entries[Index].FieldIndex, Index + 1);
	EXPECT_EQ(Entries[0].Placement, Durin::EPackageBulkDataPlacement::External);
	EXPECT_EQ(Entries[0].SegmentOffset, 0u);
	EXPECT_EQ(Entries[1].SegmentOffset, 16u);
	EXPECT_EQ(Entries[1].StoredSize, Element.Bytes.size());
	EXPECT_EQ(Entries[1].ContentId, Durin::FXxHash128::HashBuffer(Element.Bytes));
	EXPECT_EQ(Entries[2].Placement, Durin::EPackageBulkDataPlacement::Inline);
	EXPECT_EQ(Entries[2].Alignment, 8u);
	EXPECT_EQ(Entries[2].LogicalSize, 3u);
	const auto Expected = Entries;
	for (auto Policy : {Package::EExternalBulkPolicy::Load, Package::EExternalBulkPolicy::ValidateOnly})
	{
		Entries.clear();
		ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Path, Tables, Policy, &Entries));
		EXPECT_EQ(Entries, Expected);
	}
	Entries.assign(1, Expected.back());
	Bulk.back() ^= std::byte{1};
	EXPECT_FALSE(Package::ReadPackage(Main, Bulk, Path, Tables, Package::EExternalBulkPolicy::Load, &Entries));
	ASSERT_EQ(Entries.size(), 1u);
	EXPECT_EQ(Entries.front(), Expected.back());
}

TEST(FPackageReaderContractTests, LoadImageRestoresExportsOutOfOrderAfterSourceRelease)
{
	auto Fixture = MakeFixture();
	auto Child = Fixture.Exports.front();
	ASSERT_TRUE(Package::FPackageIndex::TryExport(0, Child.Outer));
	Child.ObjectName = "Inner";
	Child.Properties.back().bNative = true;
	Fixture.Exports.push_back(std::move(Child));
	const auto& Path = Fixture.Metadata.PackagePath;
	Package::FPackageLoadImage Image;
	Package::FLinkerTables Expected;
	{
		Durin::FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
		ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Expected));
		ASSERT_TRUE(Image.Read(Main, Bulk.size(), Path));
	}
	for (size_t Index : {1u, 0u})
	{
		auto Data = Image.TakeExport(Index);
		const auto& Tags = Expected.Exports[Index].Properties;
		ASSERT_EQ(Data.Fields.size(), Tags.size());
		for (size_t I = 0; I < Tags.size(); ++I)
		{
			const auto& Field = Data.Fields[I];
			EXPECT_EQ(Image.Tables.Names.at(Field.Name - 1), Tags[I].FieldName);
			const auto [Provenance, Native] = Data.FieldFlags(Field, true);
			EXPECT_EQ(Provenance, Tags[I].Provenance);
			EXPECT_EQ(Native, Tags[I].bNative);
			uint32 Next = Field.Offset, Count = 0;
			Package::FSerializedValue Leaf;
			ASSERT_TRUE(Data.Read(Image.Tables, Field.Type, Next, Leaf, Count));
			if (Field.Type.GetKind() == EValueKind::Map)
			{
				ASSERT_EQ(Count, 2u);
				for (size_t J = 0; J < Tags[I].Value.Elements.size(); ++J)
				{
					Package::FSerializedValue Item;
					ASSERT_TRUE(Data.Read(Image.Tables, Field.Type.GetParameter(J % 2), Next, Item, Count));
					EXPECT_EQ(Item, Tags[I].Value.Elements[J]);
				}
			}
			else EXPECT_EQ(Leaf, Tags[I].Value);
		}
	}
}

TEST(FPackageFormatContractTests, MultipleTopLevelAssetsRoundTripAndProjectExactRegistry)
{
	EnsurePathMount();
	Package::FLinkerTables Linker = MakeFixture();
	Linker.Exports.push_back({.ObjectName = "Secondary", .ClassName = "Example::Secondary"});
	Package::FPackageIndex SecondaryExport;
	Durin::FTopLevelAssetPath SecondaryPath;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(1, SecondaryExport));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
		Linker.Metadata.PackagePath, "Secondary", SecondaryPath));
	Linker.Metadata.TopLevelAssets.push_back(
		{SecondaryExport, SecondaryPath, "Example::Secondary"});
	Durin::FSoftObjectPath Redirect;
	ASSERT_TRUE(Durin::FSoftObjectPath::TryCreate(
		"/Game/Target.Target:Subobject", Redirect));
	Linker.Metadata.TopLevelAssets[1].RedirectDestination = Redirect;
	Durin::FAssetRegistryTagsContext Tags(Linker.Metadata.TopLevelAssets[0].TagsAndValues);
	Tags.AddTag(Durin::FName{}, "ignored");
	Tags.AddTag("Removed", "old");
	Tags.AddTag("Removed", "");
	Tags.AddTag("Source_2", "old");
	Tags.AddTag("Source_2", "second");
	Tags.AddTag("Source_1", "first");
	Linker.Metadata.TopLevelAssets[1].TagsAndValues.emplace("Source_1", "secondary");

	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	Package::FPackageMetadata Saved;
	Package::FPackageWriterResult WriterDiagnostic;
	ASSERT_TRUE((WriterDiagnostic = Package::WritePackage(Linker, Main, Bulk, &Saved)))
		<< Durin::ObjectPackage::FormatPackageError(WriterDiagnostic);
	EXPECT_EQ(Read<uint32>(Main, 4), Package::DastFormatVersion);
	Package::FPackageMetadata Registry;
	Package::FPackageReaderResult ReaderDiagnostic;
	ASSERT_TRUE((ReaderDiagnostic = Package::ReadPackageRegistry(
		std::span(Main).first(static_cast<size_t>(ReadSummary(Main).ImportOffset)),
		Main.size(), Bulk.size(), Linker.Metadata.PackagePath, Registry))) << Durin::ObjectPackage::FormatPackageError(ReaderDiagnostic);
	EXPECT_EQ(Saved, Registry);
	EXPECT_EQ(Saved.Summary.ImportOffset, ReadSummary(Main).ImportOffset);
	ASSERT_EQ(Registry.TopLevelAssets.size(), 2u);
	EXPECT_EQ(Registry.TopLevelAssets[0].Export.ToRaw(), 1);
	EXPECT_EQ(Registry.TopLevelAssets[0].AssetPath.ToString(),
		"/Game/WriterFixture.Secondary");
	EXPECT_EQ(Registry.TopLevelAssets[0].RedirectDestination, Redirect);
	EXPECT_EQ(Registry.TopLevelAssets[0].TagsAndValues.at("Source_1"), "secondary");
	const auto& PrimaryTags = Registry.TopLevelAssets[1].TagsAndValues;
	ASSERT_EQ(PrimaryTags.size(), 2u);
	EXPECT_EQ(PrimaryTags.at("source_1"), "first");
	EXPECT_EQ(PrimaryTags.at("Source_2"), "second");
	EXPECT_EQ(Registry.TopLevelAssets[1].AssetPath.ToString(),
		"/Game/WriterFixture.WriterFixture");

	Package::FLinkerTables Decoded;
	ASSERT_TRUE((ReaderDiagnostic = Package::ReadPackage(Main, Bulk, Linker.Metadata.PackagePath,
		Decoded))) << Durin::ObjectPackage::FormatPackageError(ReaderDiagnostic);
	Durin::FByteBuffer ReemittedMain;
	Durin::FByteBuffer ReemittedBulk;
	ASSERT_TRUE((WriterDiagnostic = Package::WritePackage(
		Decoded, ReemittedMain, ReemittedBulk)));
	EXPECT_EQ(ReemittedMain, Main);
	EXPECT_EQ(ReemittedBulk, Bulk);
}

TEST(FPackageFormatContractTests, RegistryTagsAreCanonicalAndRejectDuplicateNames)
{
	auto Fixture = MakeFixture();
	auto& Tags = Fixture.Metadata.TopLevelAssets.front().TagsAndValues;
	Tags = {{"TagA", "A"}, {"TagB", "B"}};
	Durin::FByteBuffer Main, Bulk, Other, OtherBulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Tags = {{"TagB", "B"}, {"TagA", "A"}};
	ASSERT_TRUE(Package::WritePackage(Fixture, Other, OtherBulk));
	EXPECT_EQ(Main, Other);
	auto Summary = ReadSummary(Main);
	const auto Key = Bytes({'T', 'a', 'g', 'B'});
	const auto Match = std::ranges::search(std::span(Main).subspan(Summary.AssetRegistryDataOffset,
		Summary.ImportOffset - Summary.AssetRegistryDataOffset), Key);
	ASSERT_FALSE(Match.empty());
	Match.back() = std::byte{'A'};
	ASSERT_TRUE(Summary.Finalize(Main, Bulk));
	Package::FPackageMetadata Registry;
	EXPECT_FALSE(Package::ReadPackageRegistry(Main, Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry));
}

TEST(FPackageFormatContractTests, SummaryOwnsPackageFlagsAndChecksTheirFullWireWidth)
{
	using Durin::EPackageFlags;
	auto Fixture = MakeFixture();
	auto& Flags = Fixture.Metadata.Summary.PackageFlags;
	Flags = EPackageFlags::CookGenerated | EPackageFlags::ContainsMap;
	// Even names previously used by the wire codec now have ordinary tag semantics.
	auto& Tags = Fixture.Metadata.TopLevelAssets.front().TagsAndValues;
	Tags = {{"Durin.MapRole", "user data"}, {"Durin.PackageFlags", "0"}};
	Durin::FByteBuffer Main, Bulk;
	Package::FPackageMetadata Saved, Registry;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk, &Saved));
	EXPECT_EQ(Read<uint32>(Main, 4), Package::DastFormatVersion);
	EXPECT_EQ(Read<uint32>(Main, 44), static_cast<uint32>(Flags));
	EXPECT_EQ(Saved.Summary.SerializedSize, 136u);
	EXPECT_EQ(Saved.Summary.PackageFlags, Flags);
	const auto Header = std::span(Main).first(Saved.Summary.ImportOffset);
	ASSERT_TRUE(Package::ReadPackageRegistry(Header, Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry));
	EXPECT_EQ(Registry.Summary, Saved.Summary);
	EXPECT_TRUE(Registry.Summary.VerifySavedHash(Main));
	EXPECT_EQ(Registry.CustomVersions, Fixture.Metadata.CustomVersions);
	EXPECT_EQ(Registry.ExportClasses, Saved.ExportClasses);
	EXPECT_FALSE(Registry.ExportClasses.empty());
	EXPECT_EQ(Registry.TopLevelAssets.front().TagsAndValues, Tags);

	Write<uint32>(Main, 44, 0);
	const auto Changed = Package::ReadPackageRegistry(Header, Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry);
	EXPECT_EQ(Changed.Failure, Package::EPackageReaderFailure::HashMismatch);
	for (const auto Invalid : {static_cast<uint32>(EPackageFlags::PlayInEditor), 0x80000000u})
	{
		Write<uint32>(Main, 44, Invalid);
		Package::FPackageFileSummary Summary;
		EXPECT_FALSE(Summary.Read(Header, Main.size()));
	}
	Flags |= EPackageFlags::PlayInEditor;
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
}

TEST(FPackageFormatContractTests, SerializesOnlyLoadableFlagsForEachExport)
{
	auto Fixture = MakeReferenceFixture(false);
	using Durin::EObjectFlags;
	Fixture.Exports[0].ObjectFlags = EObjectFlags::Public | EObjectFlags::Transactional | EObjectFlags::Intrinsic;
	Fixture.Exports[1].ObjectFlags = EObjectFlags::Standalone | EObjectFlags::DefaultSubobject | EObjectFlags::Transient;
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Decoded));
	ASSERT_EQ(Decoded.Exports.size(), 2u);
	EXPECT_EQ(Decoded.Exports[0].ObjectFlags, EObjectFlags::Public | EObjectFlags::Transactional);
	EXPECT_EQ(Decoded.Exports[1].ObjectFlags, EObjectFlags::Standalone | EObjectFlags::DefaultSubobject);
}

TEST(FPackageWriterContractTests, DiscoveryStopsBeforeImports)
{
	const auto Fixture = MakeFixture();
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto Summary = ReadSummary(Main);
	Main[Summary.ImportOffset] ^= std::byte{1};
	Package::FPackageMetadata Catalog;
	ASSERT_TRUE(Package::ReadPackageRegistry(std::span(Main).first(Summary.ImportOffset),
		Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Catalog));
	EXPECT_EQ(Catalog.Summary, Summary);
	Package::FLinkerTables Linker;
	EXPECT_FALSE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Linker));
}

TEST(FPackageWriterContractTests, EquivalentDiscoveryOrdersProduceIdenticalBytes)
{
	const Package::FLinkerTables Canonical = MakeFixture(false);
	const Package::FLinkerTables Shuffled = MakeFixture(true);
	Durin::FByteBuffer MainA, BulkA, MainB, BulkB;
	ASSERT_TRUE(Package::WritePackage(Canonical, MainA, BulkA));
	ASSERT_TRUE(Package::WritePackage(Shuffled, MainB, BulkB));
	EXPECT_EQ(MainA, MainB);
	EXPECT_EQ(BulkA, BulkB);
}

TEST(FPackageWriterContractTests, NumericContainersUseDeclaredWidthsAndCanonicalMapOrder)
{
	auto Fixture = MakeFixture();
	auto& Field = Fixture.Exports.front().Properties.back();
	const auto I16 = FPropertyTypeName::TryIntern(EValueKind::I16);
	const auto Enum = FPropertyTypeName::TryIntern(EValueKind::Enum, "Example::Signed", uint64(EValueKind::I8));
	Field.Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{I16, Enum});
	Field.Value = {.Bytes = Bytes({1, 0, 0xff, 0, 0x80, 0x7f})};
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Loaded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	const auto& Sorted = Loaded.Exports.front().Properties.back();
	ASSERT_EQ(Sorted.Type, Field.Type);
	const Package::FContainerLayout Map(Sorted.Type);
	ASSERT_EQ(Map.Count(Sorted.Value), 2u);
	Package::FSerializedValue Scratch;
	EXPECT_EQ(Map.At(Sorted.Value, 0, 0, Scratch).Signed, -32768);
	EXPECT_EQ(Map.At(Sorted.Value, 0, 1, Scratch).Signed, 127);
	EXPECT_EQ(Map.At(Sorted.Value, 1, 0, Scratch).Signed, 1);
	EXPECT_EQ(Map.At(Sorted.Value, 1, 1, Scratch).Signed, -1);

	const auto Array = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0,
		std::array{FPropertyTypeName::TryIntern(EValueKind::F32)});
	Field.Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{Array});
	Field.Value = {.Elements = {{}, {.Bytes = Bytes({0, 0, 0, 0x80, 1, 0, 0xc0, 0x7f})}}};
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	const auto& Nested = Loaded.Exports.front().Properties.back();
	ASSERT_EQ(Nested.Type, Field.Type);
	const Package::FContainerLayout Outer(Nested.Type), Inner(Array);
	ASSERT_EQ(Outer.Count(Nested.Value), 2u);
	EXPECT_EQ(Inner.Count(Outer.At(Nested.Value, 0, 0, Scratch)), 0u);
	const auto& Values = Outer.At(Nested.Value, 1, 0, Scratch);
	ASSERT_EQ(Inner.Count(Values), 2u);
	EXPECT_EQ(Inner.At(Values, 0, 0, Scratch).FloatingBits, 0x80000000u);
	EXPECT_EQ(Inner.At(Values, 1, 0, Scratch).FloatingBits, 0x7fc00000u);
}

TEST(FPackageWriterContractTests, InvalidNumericContainerStorageFailsAtomically)
{
	auto Fixture = MakeFixture();
	auto& Field = Fixture.Exports.front().Properties.back();
	Durin::FByteBuffer Main = Bytes({7}), Bulk = Bytes({8});
	auto Reject = [&](EValueKind Kind, Package::FSerializedValue Value) {
		Field.Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{FPropertyTypeName::TryIntern(Kind)});
		Field.Value = std::move(Value);
		auto Result = Package::WritePackage(Fixture, Main, Bulk);
		EXPECT_FALSE(Result);
		EXPECT_EQ(Result.Reason, Package::EPackageWriterReason::ContainerShape);
		EXPECT_EQ(Main, Bytes({7}));
		EXPECT_EQ(Bulk, Bytes({8}));
	};
	Reject(EValueKind::I32, {.Bytes = Bytes({1, 0, 0})});
	Reject(EValueKind::Bool, {.Bytes = Bytes({2})});
	Reject(EValueKind::U8, {.Elements = {{.Unsigned = 1}}});
	Reject(EValueKind::String, {.Bytes = Bytes({0})});
}

TEST(FPackageWriterContractTests, FailuresAreTypedAndAtomic)
{
	Package::FLinkerTables Invalid = MakeFixture();
	Invalid.Exports.front().Properties[1].Value.BulkAlignment = 3;
	Durin::FByteBuffer Main = Bytes({1, 2, 3});
	Durin::FByteBuffer Bulk = Bytes({4, 5});
	const auto OriginalMain = Main;
	const auto OriginalBulk = Bulk;
	Package::FPackageWriterResult Diagnostic;
	EXPECT_FALSE((Diagnostic = Package::WritePackage(Invalid, Main, Bulk)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageWriterFailure::InvalidBulkData);
	EXPECT_EQ(Main, OriginalMain);
	EXPECT_EQ(Bulk, OriginalBulk);
	EXPECT_FALSE((Diagnostic = Package::WritePackage(MakeFixture(), Main, Main)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageWriterFailure::AliasedOutput);
	EXPECT_EQ(Main, OriginalMain);
}

TEST(FPackageWriterContractTests, MapOrderDeterminesExternalBulkOffsets)
{
	auto Fixture = MakeFixture();
	auto& Properties = Fixture.Exports.front().Properties;
	auto& Map = Properties.back();
	Map.Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0,
		std::array{Map.Type.GetParameter(0), Properties[1].Type});
	auto Payload = Properties[1].Value;
	Payload.BulkAlignment = 8;
	Payload.Bytes = Bytes({5, 6});
	Map.Value.Elements = {{.Text = "z"}, Payload, {.Text = "a"}, Payload};
	Map.Value.Elements[3].Bytes = Bytes({3, 4});
	Durin::FByteBuffer Main, Bulk;
	Package::FPackageMetadata Saved;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk, &Saved));
	EXPECT_EQ(Bulk, Bytes({0xaa, 0xbb, 0xcc, 0xdd, 0, 0, 0, 0, 3, 4, 0, 0, 0, 0, 0, 0, 5, 6}));

	Package::FLinkerTables Partial, Full;
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Fixture.Metadata.PackagePath, Partial));
	EXPECT_EQ(Partial.Metadata, Saved);
	const auto& Entries = Partial.Exports.front().Properties.back().Value.Elements;
	ASSERT_EQ(Entries.size(), 4u);
	EXPECT_FALSE(Entries[1].bBulkPayloadAvailable);
	EXPECT_EQ(Entries[1].BulkOffset, 8u);
	EXPECT_EQ(Entries[3].BulkOffset, 16u);
	Package::FLinkerTables Validated;
	const auto Policy = Package::EExternalBulkPolicy::ValidateOnly;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Validated, Policy));
	const auto& Deferred = Validated.Exports.front().Properties.back().Value.Elements;
	ASSERT_EQ(Deferred.size(), 4u);
	EXPECT_FALSE(Deferred[1].bBulkPayloadAvailable);
	EXPECT_TRUE(Deferred[1].Bytes.empty());
	EXPECT_EQ(Deferred[1].BulkStoredSize, 2u);
	EXPECT_EQ(Deferred[1].BulkOffset, 8u);
	auto Corrupt = Bulk;
	Corrupt[4] = std::byte{1};
	EXPECT_EQ(Package::ReadPackage(Main, Corrupt, Fixture.Metadata.PackagePath, Validated, Policy).Reason,
		Package::EPackageReaderReason::BulkRange);
	Corrupt = Bulk;
	Corrupt[8] ^= std::byte{1};
	EXPECT_EQ(Package::ReadPackage(Main, Corrupt, Fixture.Metadata.PackagePath, Validated, Policy).Reason,
		Package::EPackageReaderReason::BulkHash);
	auto WrongDigest = Main;
	Rehash(WrongDigest, Corrupt);
	EXPECT_EQ(Package::ReadPackage(WrongDigest, Bulk, Fixture.Metadata.PackagePath, Validated, Policy).Reason,
		Package::EPackageReaderReason::ExternalBulkHash);
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Full));
	EXPECT_EQ(Full.Metadata, Saved);
	EXPECT_EQ(Full.Exports.front().Properties.back().Value.Elements[1].Bytes, Bytes({3, 4}));
	Durin::FByteBuffer Rewritten, RewrittenBulk;
	ASSERT_TRUE(Package::WritePackage(Full, Rewritten, RewrittenBulk));
	EXPECT_EQ(Rewritten, Main);
	EXPECT_EQ(RewrittenBulk, Bulk);
}

TEST(FPackageWriterContractTests, EmptyExternalSegmentUsesZeroExtentAndDigest)
{
	Package::FLinkerTables Linker = MakeFixture();
	Linker.Exports.front().Properties[1].Value.BulkStorage = Package::EBulkStorageKind::Inline;
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(Linker, Main, Bulk));
	EXPECT_TRUE(Bulk.empty());
	const auto Summary = ReadSummary(Main);
	EXPECT_EQ(Summary.BulkDataSize, 0u);
	EXPECT_TRUE(Summary.BulkDataHash.IsZero());
}

TEST(FPackageWriterContractTests, RedirectWithoutBulkHasNoSidecar)
{
	Package::FLinkerTables Linker = MakeFixture();
	Linker.Metadata.TopLevelAssets.front().RedirectDestination =
		ObjectPath("/Game/RedirectTarget.RedirectTarget");
	std::erase_if(Linker.Exports.front().Properties, [](const Package::FPropertyTag& Property)
	{ return Property.Type.GetKind() == EValueKind::BulkData; });
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(Linker, Main, Bulk));
	EXPECT_TRUE(Bulk.empty());
}

TEST(FPackageWriterContractTests, NativeValuesCanonicalizeNanPayloads)
{
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	Package::FPackageWriterResult Diagnostic;
	ASSERT_TRUE((Diagnostic = Package::WritePackage(MakeAllKindsFixture(), Main, Bulk)))
		<< Diagnostic.LogicalPath << ": " << Durin::ObjectPackage::FormatPackageError(Diagnostic);
	EXPECT_TRUE(Bulk.empty());

	Durin::FByteBuffer AlternateNanMain;
	ASSERT_TRUE(Package::WritePackage(MakeAllKindsFixture(0x7fffffffu), AlternateNanMain, Bulk));
	EXPECT_EQ(Main, AlternateNanMain);
}

TEST(FPackageWriterContractTests, MapCollisionsAndInvalidTopologyFailAtomically)
{
	Package::FLinkerTables InvalidMap = MakeFixture();
	auto& Elements = InvalidMap.Exports.front().Properties.back().Value.Elements;
	Elements[2].Text = Elements[0].Text;
	Durin::FByteBuffer Main = Bytes({7});
	Durin::FByteBuffer Bulk = Bytes({8});
	Package::FPackageWriterResult Diagnostic;
	EXPECT_FALSE((Diagnostic = Package::WritePackage(InvalidMap, Main, Bulk)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageWriterFailure::DuplicateIdentity);
	EXPECT_EQ(Main, Bytes({7}));
	EXPECT_EQ(Bulk, Bytes({8}));

	Package::FLinkerTables Cyclic = MakeFixture();
	Cyclic.Exports.front().Outer = Cyclic.Metadata.TopLevelAssets.front().Export;
	EXPECT_FALSE((Diagnostic = Package::WritePackage(Cyclic, Main, Bulk)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageWriterFailure::InvalidTopology);
	EXPECT_EQ(Main, Bytes({7}));
	EXPECT_EQ(Bulk, Bytes({8}));
}

TEST(FPackageWriterContractTests, ImportExportAndReferenceIdsRemapAcrossShuffledTables)
{
	const Package::FLinkerTables A = MakeReferenceFixture(false);
	const Package::FLinkerTables B = MakeReferenceFixture(true);
	Durin::FByteBuffer MainA, BulkA, MainB, BulkB;
	Package::FPackageWriterResult Diagnostic;
	ASSERT_TRUE((Diagnostic = Package::WritePackage(A, MainA, BulkA))) << Durin::ObjectPackage::FormatPackageError(Diagnostic);
	ASSERT_TRUE((Diagnostic = Package::WritePackage(B, MainB, BulkB))) << Durin::ObjectPackage::FormatPackageError(Diagnostic);
	EXPECT_EQ(MainA, MainB);
	EXPECT_EQ(BulkA, BulkB);
}

TEST(FPackageReaderContractTests, RegistryProjectionUsesOnlyDeclaredFrontMatter)
{
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	auto Fixture = MakeFixture();
	auto& Summary = Fixture.Metadata;
	Summary.HardPackageDependencies.push_back(PackagePath("/Game/HardA"));
	Summary.BuildPackageDependencies = Summary.HardPackageDependencies;
	Summary.SearchableNames.push_back("SearchB");
	auto& Asset = Summary.TopLevelAssets.front();
	ASSERT_TRUE(Durin::FPrimaryAssetId::TryParse("Type:WriterFixture", Asset.PrimaryAssetId));
	ASSERT_TRUE(Asset.AssetBundleData.AddBundleAsset(Durin::FName("Game"), Asset.AssetPath));
	Package::FPackageMetadata Saved;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk, &Saved));
	const uint64 HeaderBytes = ReadSummary(Main).ImportOffset;
	Package::FPackageMetadata Registry;
	Package::FPackageReaderResult Diagnostic;
	ASSERT_TRUE((Diagnostic = Package::ReadPackageRegistry(std::span(Main).first(static_cast<size_t>(HeaderBytes)),
		Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry))) << Durin::ObjectPackage::FormatPackageError(Diagnostic);
	EXPECT_EQ(Saved, Registry);
	EXPECT_EQ(Registry.PackagePath, Fixture.Metadata.PackagePath);
	ASSERT_EQ(Registry.TopLevelAssets.size(), 1u);
	EXPECT_EQ(Registry.TopLevelAssets.front().AssetClassName, "Example::WriterAsset");
	EXPECT_EQ(Registry.TopLevelAssets.front().Export.ToRaw(), 1);
	EXPECT_EQ(Registry.Summary.ExportCount, 1u);
	ASSERT_EQ(Registry.HardPackageDependencies.size(), 2u);
	EXPECT_EQ(Registry.HardPackageDependencies[0].ToString(), "/Game/HardA");
	EXPECT_EQ(Registry.HardPackageDependencies[1].ToString(), "/Game/HardB");
	EXPECT_EQ(Registry.SoftPackageDependencies, Fixture.Metadata.SoftPackageDependencies);
	EXPECT_EQ(Registry.SearchableNames, (std::vector<std::string>{"SearchA", "SearchB"}));
	EXPECT_EQ(Registry.BuildPackageDependencies, Registry.HardPackageDependencies);
	EXPECT_EQ(Registry.Summary.BulkDataSize, Bulk.size());
	EXPECT_EQ(Registry.Summary.BulkDataHash, Durin::FXxHash128::HashBuffer(Bulk));
}

TEST(FPackageFormatContractTests, RegistryUsesSerializedByteOrderWithOrWithoutProjection)
{
	auto Linker = MakeFixture();
	Package::FPackageIndex Index;
	Durin::FTopLevelAssetPath Path;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(1, Index));
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(Linker.Metadata.PackagePath, "apple", Path));
	Linker.Exports.push_back({.ObjectName = "apple", .ClassName = "Example::Secondary"});
	auto& Assets = Linker.Metadata.TopLevelAssets;
	Assets.insert(Assets.begin(), {Index, Path, "Example::Secondary"});

	Durin::FByteBuffer Main, Bulk, OtherMain, OtherBulk;
	Package::FPackageMetadata Saved, ReadBack;
	ASSERT_TRUE(Package::WritePackage(Linker, Main, Bulk, &Saved));
	ASSERT_TRUE(Package::WritePackage(Linker, OtherMain, OtherBulk));
	EXPECT_EQ(Main, OtherMain);
	EXPECT_EQ(Bulk, OtherBulk);
	ASSERT_TRUE(Package::ReadPackageRegistry(std::span(Main).first(static_cast<size_t>(ReadSummary(Main).ImportOffset)),
		Main.size(), Bulk.size(), Linker.Metadata.PackagePath, ReadBack));
	EXPECT_EQ(Saved, ReadBack);
	ASSERT_EQ(Saved.TopLevelAssets.size(), 2u);
	EXPECT_EQ(Saved.TopLevelAssets.back().AssetPath, Path);
}

TEST(FPackageFormatContractTests, RejectsAmbiguousPrimaryAssetIdWithOrWithoutProjection)
{
	auto Linker = MakeFixture();
	Linker.Metadata.TopLevelAssets.front().PrimaryAssetId = {
		Durin::FPrimaryAssetType(Durin::FName("Invalid:Type")), Durin::FName("Asset")};
	Durin::FByteBuffer Main, Bulk;
	Package::FPackageMetadata Saved;
	EXPECT_FALSE(Package::WritePackage(Linker, Main, Bulk, &Saved));
	EXPECT_FALSE(Package::WritePackage(Linker, Main, Bulk));
}

TEST(FPackageReaderContractTests, CanonicalFixturesReadAndWriteByteIdentically)
{
	for (const Package::FLinkerTables& Source : {MakeFixture(), MakeFixture(true),
		MakeAllKindsFixture(), MakeReferenceFixture(false), MakeReferenceFixture(true)})
	{
		Durin::FByteBuffer Main;
		Durin::FByteBuffer Bulk;
		ASSERT_TRUE(Package::WritePackage(Source, Main, Bulk));
		Package::FLinkerTables Decoded;
		Package::FPackageReaderResult Diagnostic;
		ASSERT_TRUE((Diagnostic = Package::ReadPackage(Main, Bulk, Source.Metadata.PackagePath, Decoded)))
			<< Diagnostic.LogicalPath << ": " << Durin::ObjectPackage::FormatPackageError(Diagnostic);
		Package::FPackageMetadata Metadata;
		ASSERT_TRUE(Package::ValidatePackage(Main, Bulk, Source.Metadata.PackagePath, Metadata));
		EXPECT_EQ(Metadata, Decoded.Metadata);
		Durin::FByteBuffer RoundTripMain;
		Durin::FByteBuffer RoundTripBulk;
		ASSERT_TRUE(Package::WritePackage(Decoded, RoundTripMain, RoundTripBulk));
		EXPECT_EQ(RoundTripMain, Main);
		EXPECT_EQ(RoundTripBulk, Bulk);
	}

	Package::FLinkerTables Redirect = MakeFixture();
	Redirect.Metadata.TopLevelAssets.front().RedirectDestination =
		ObjectPath("/Game/RedirectTarget.RedirectTarget");
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(Redirect, Main, Bulk));
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Redirect.Metadata.PackagePath, Decoded));
	EXPECT_EQ(Decoded.Metadata.TopLevelAssets.front().RedirectDestination,
		ObjectPath("/Game/RedirectTarget.RedirectTarget"));
}

TEST(FPackageReaderContractTests, StoredPluginReferencesSurviveAnUnavailableMount)
{
	using namespace Durin;
	auto Fixture = MakeFixture();
	constexpr std::string_view PluginPackage = "/Plugins/DisabledFixture/Materials/Water";
	FByteBuffer Main, Bulk;
	FPackagePath Dependency;
	{
		const std::array Mounts{
			FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::Test, .Root = std::filesystem::current_path() / "Game"},
			FMountPoint{.VirtualRoot = "/Plugins/DisabledFixture/", .Owner = EMountOwner::Test,
				.Root = std::filesystem::current_path() / "DisabledFixture"}};
		Testing::FScopedMountRegistryFixture Mounted(Mounts);
		ASSERT_TRUE(Mounted.IsValid()) << Mounted.GetError();
		ASSERT_TRUE(FPackagePath::TryCreate(PluginPackage, Dependency));
		Fixture.Metadata.SoftPackageDependencies = {Dependency};
		ASSERT_TRUE(FSoftObjectPath::TryCreate("/Plugins/DisabledFixture/Materials/Water.Water",
			Fixture.Metadata.TopLevelAssets.front().RedirectDestination));
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	}
	FPackagePath Strict;
	EXPECT_FALSE(FPackagePath::TryCreate(PluginPackage, Strict));
	EXPECT_FALSE(FPackagePath::TryCreateSerializedReference("/Plugins/DisabledFixture/../Water", Strict));
	EXPECT_FALSE(FPackagePath::TryCreateSerializedReference("/Unknown/Materials/Water", Strict));

	Package::FPackageMetadata Catalog;
	const auto FrontMatter = std::span(Main).first(static_cast<size_t>(ReadSummary(Main).ImportOffset));
	const auto Result = Package::ReadPackageRegistry(FrontMatter, Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Catalog);
	ASSERT_TRUE(Result) << Package::FormatPackageError(Result);
	EXPECT_EQ(Catalog.SoftPackageDependencies, std::vector{Dependency});
	EXPECT_EQ(Catalog.TopLevelAssets.front().RedirectDestination, Fixture.Metadata.TopLevelAssets.front().RedirectDestination);
	Package::FLinkerTables Linker;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Linker));
	EXPECT_EQ(Linker.Metadata.SoftPackageDependencies, std::vector{Dependency});
}

TEST(FPackageReaderContractTests, HeaderPayloadAndBulkFailuresAreAtomic)
{
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	const Package::FLinkerTables Fixture = MakeFixture();
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Sentinel;
	Sentinel.Metadata.PackagePath = PackagePath("/Game/Sentinel");
	Package::FPackageReaderResult Diagnostic;

	Durin::FByteBuffer CorruptHeader = Main;
	CorruptHeader[48] ^= std::byte{1};
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(CorruptHeader, Bulk, Fixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::HashMismatch);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");

	Durin::FByteBuffer CorruptSection = Main;
	CorruptSection.back() ^= std::byte{1};
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(CorruptSection, Bulk, Fixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::HashMismatch);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");

	Durin::FByteBuffer CorruptBulk = Bulk;
	CorruptBulk.front() ^= std::byte{1};
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(Main, CorruptBulk, Fixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::HashMismatch);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");
}

TEST(FPackageReaderContractTests, CompleteImagesVerifySavedHashBeforeParsingDirectoryOrPayload)
{
	auto Fixture = MakeFixture();
#if DURIN_WITH_EDITORONLY_DATA
	Fixture.Thumbnails.emplace("WriterFixture", Durin::FObjectThumbnail{1, 1, {std::byte{55}}});
#endif
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto Summary = ReadSummary(Main);
	const auto& Path = Fixture.Metadata.PackagePath;
	Package::FLinkerTables Output;
	Output.Metadata.PackagePath = PackagePath("/Game/Sentinel");
	for (auto Offset : {Summary.ExportOffset, Summary.ValuesOffset, Summary.ThumbnailTableOffset, Summary.ThumbnailImagesOffset})
	{
		if (!Offset) continue;
		SCOPED_TRACE(Offset);
		Main[Offset] ^= std::byte{1};
		for (bool Metadata : {false, true})
		{
			const auto Result = Metadata ? Package::ReadPackageMetadata(Main, Bulk.size(), Path, Output)
				: Package::ReadPackage(Main, Bulk, Path, Output);
			EXPECT_EQ(Result.Failure, Package::EPackageReaderFailure::HashMismatch);
			EXPECT_EQ(Result.LogicalPath, "SavedHash");
			EXPECT_EQ(Output.Metadata.PackagePath.ToString(), "/Game/Sentinel");
		}
		// Supplying more than the prefix must not change directory-only verification.
		Package::FPackageDirectory Directory;
		const auto Partial = Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory);
		if (Offset < Summary.ValuesOffset)
		{
			EXPECT_EQ(Partial.Failure, Package::EPackageReaderFailure::HashMismatch);
			EXPECT_EQ(Partial.LogicalPath, "Directory");
		}
		else EXPECT_TRUE(Partial);
		Main[Offset] ^= std::byte{1};
	}
}

TEST(FPackageReaderContractTests, IndependentExportSlicesCheckTheirOwnDigest)
{
	const auto Fixture = MakeFixture();
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	auto Summary = ReadSummary(Main);
	ASSERT_EQ(Summary.ExportCount, 1u);
	// Alter only the export digest, then regenerate the directory and image digests.
	Main[Summary.DependencyOffset - 16] ^= std::byte{1};
	ASSERT_TRUE(Summary.Finalize(Main, Bulk));
	const auto& Path = Fixture.Metadata.PackagePath;
	Package::FLinkerTables Loaded;
	EXPECT_TRUE(Package::ReadPackage(Main, Bulk, Path, Loaded));
	EXPECT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Loaded));
	Package::FPackageDirectory Directory;
	ASSERT_TRUE(Package::ReadPackageDirectory(Durin::FByteView(Main).first(Summary.ValuesOffset),
		Main.size(), Bulk.size(), Path, Directory));
	ASSERT_EQ(Directory.Ranges.size(), 1u);
	const auto& Range = Directory.Ranges.front();
	EXPECT_FALSE(Range.Verify(Durin::FByteView(Main).subspan(Range.Offset, Range.Size)));
}

TEST(FPackageReaderContractTests, WrongIdentityAndTruncatedFrontMatterDoNotPublishRegistry)
{
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	const Package::FLinkerTables Fixture = MakeFixture();
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const uint64 HeaderBytes = ReadSummary(Main).ImportOffset;
	Package::FPackageMetadata Registry{.PackagePath = PackagePath("/Game/Sentinel")};
	Package::FPackageReaderResult Diagnostic;
	EXPECT_FALSE((Diagnostic = Package::ReadPackageRegistry(
		std::span(Main).first(static_cast<size_t>(HeaderBytes)), Main.size(), Bulk.size(),
		PackagePath("/Game/Missing"), Registry)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::InvalidRegistry);
	EXPECT_EQ(Registry.PackagePath.ToString(), "/Game/Sentinel");
	EXPECT_FALSE((Diagnostic = Package::ReadPackageRegistry(
		std::span(Main).first(static_cast<size_t>(HeaderBytes - 1)), Main.size(), Bulk.size(),
		Fixture.Metadata.PackagePath, Registry)));
	EXPECT_EQ(Registry.PackagePath.ToString(), "/Game/Sentinel");
}

TEST(FPackageReaderContractTests, RetiredAndFutureVersionsFailWithoutPublishing)
{
	for (uint32 Version : {Package::DastFormatVersion - 1, Package::DastFormatVersion + 1})
	{
		auto Fixture = MakeFixture();
		Durin::FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
		const auto HeaderBytes = ReadSummary(Main).ImportOffset;
		Write<uint32>(Main, 4, Version);
		Package::FLinkerTables Sentinel;
		Sentinel.Metadata.PackagePath = PackagePath("/Game/Sentinel");
		Package::FPackageReaderResult Diagnostic;
		EXPECT_FALSE((Diagnostic = Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Sentinel)));
		EXPECT_EQ(Diagnostic.Reason, Package::EPackageReaderReason::UnsupportedVersion);
		EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");
		Package::FPackageMetadata Registry;
		EXPECT_FALSE(Package::ReadPackageRegistry(std::span(Main).first(static_cast<size_t>(HeaderBytes)),
			Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry));
	}
}

TEST(FPackageFormatContractTests, DependencyTargetsUseFinalIndicesAndStayLocalToEachExport)
{
	for (bool Cooked : {false, true})
	{
		auto Fixture = MakeReferenceFixture(true);
		Fixture.Metadata.Summary.bCooked = Cooked;
		auto& Root = Fixture.Exports.back();
		auto& Child = Fixture.Exports.front();
		Package::FPackageIndex Self, Peer;
		ASSERT_TRUE(Package::FPackageIndex::TryExport(1, Self));
		ASSERT_TRUE(Package::FPackageIndex::TryExport(0, Peer));
		const auto Hard = Root.Properties.front().Type;
		Root.Properties.push_back({.DeclaringType = Root.ClassName, .FieldName = "Links",
			.Type = FPropertyTypeName::TryIntern(EValueKind::FixedArray, {}, 4, std::array{Hard}),
			.Value = {.Elements = {{.Reference = Peer}, {}, {.Reference = Self}, {.Reference = Peer}}},
			.bNative = true});
		Child.Properties.push_back({.DeclaringType = Child.ClassName, .FieldName = "Parent",
			.Type = Hard, .Value = {.Reference = Self}});
		Durin::FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
		const auto& Path = Fixture.Metadata.PackagePath;
		Package::FPackageDirectory Directory;
		ASSERT_TRUE(Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
		ASSERT_EQ(Directory.Ranges.size(), 2u);
		const auto& Uses = Directory.Ranges.front().Dependencies;
		ASSERT_EQ(Uses.size(), Cooked ? 2u : 3u);
		Package::FPackageLoadImage Image;
		ASSERT_TRUE(Image.Read(Main, Bulk.size(), Path));
		EXPECT_EQ(Image.TakeImports(0), std::vector<Package::FExportDependency>{Uses.front()});
		EXPECT_TRUE(Image.TakeImports(1).empty());
		EXPECT_TRUE(Uses.front().Target.IsImport());
		EXPECT_EQ(Uses.front().Target.GetTableIndex(), 1u);
		EXPECT_TRUE(Uses.back().Target.IsExport());
		EXPECT_EQ(Uses.back().Target.GetTableIndex(), 1u);
		if (!Cooked)
		{
			EXPECT_EQ(Uses[1].Target.GetTableIndex(), 0u);
			ASSERT_EQ(Uses.back().Route.size(), 2u);
			EXPECT_EQ(Uses.back().Route[0].Kind, Package::EUseStep::Native);
			EXPECT_EQ(Uses.back().Route[1].Kind, Package::EUseStep::Element);
		}
		const auto& Back = Directory.Ranges.back().Dependencies;
		ASSERT_EQ(Back.size(), 1u);
		EXPECT_TRUE(Back.front().Target.IsExport());
		EXPECT_EQ(Back.front().Target.GetTableIndex(), 0u);
		Package::FLinkerTables Loaded;
		ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Loaded));
		ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Path, Loaded));
		Durin::FByteBuffer Again, Side;
		ASSERT_TRUE(Package::WritePackage(Loaded, Again, Side));
		EXPECT_EQ(Main, Again);
	}
}

TEST(FPackageReaderContractTests, RejectsBothUnusedAndUndeclaredDependenciesAfterValidHashes)
{
	for (bool Cooked : {false, true})
		for (bool HasTarget : {false, true})
		{
			auto Fixture = MakeReferenceFixture(false);
			Fixture.Metadata.Summary.bCooked = Cooked;
			Fixture.Exports.pop_back();
			if (!HasTarget) Fixture.Exports.front().Properties.front().Value.Reference = {};
			const auto& Path = Fixture.Metadata.PackagePath;
			Durin::FByteBuffer Main, Bulk;
			ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
			Package::FPackageDirectory Directory;
			ASSERT_TRUE(Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
			const auto& Range = Directory.Ranges.front();
			// The only reflected field ends in a one-byte null or import index.
			auto& Raw = Main[Range.Offset + Range.ReflectedBytes - 1];
			ASSERT_EQ(Raw, HasTarget ? std::byte{3} : std::byte{0});
			Raw ^= std::byte{3};
			Rehash(Main, Bulk);
			ASSERT_TRUE(Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
			Package::FLinkerTables Output;
			Output.Metadata.PackagePath = PackagePath("/Game/Sentinel");
			EXPECT_EQ(Package::ReadPackage(Main, Bulk, Path, Output).Reason, Package::EPackageReaderReason::Directory);
			EXPECT_EQ(Package::ReadPackageMetadata(Main, Bulk.size(), Path, Output).Reason, Package::EPackageReaderReason::Directory);
			EXPECT_EQ(Output.Metadata.PackagePath.ToString(), "/Game/Sentinel");
		}
}

TEST(FPackageFormatContractTests, DirectoryOwnsRoutesAndCookCollapsesAliasesToIdentity)
{
	for (bool Cooked : {false, true})
	{
		auto Fixture = MakeReferenceFixture(true);
		Fixture.Metadata.Summary.bCooked = Cooked;
		Fixture.Metadata.CustomVersions = {{.Guid = {1, 2, 3, 4}, .Version = 7}};
		auto& Root = Fixture.Exports.back();
		Root.bUseClassDefaults = true;
		auto& Target = Root.Properties.front();
		Target.Provenance = Package::EPropertyProvenance::Explicit;
		auto Array = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{Target.Type});
		Root.Properties.push_back({.DeclaringType = Root.ClassName, .FieldName = "Aliases",
			.Type = Array, .Value = {.Elements = {Target.Value, Target.Value}}, .bNative = true});
		Durin::FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
		const auto Summary = ReadSummary(Main);
		const auto& Path = Fixture.Metadata.PackagePath;
		Package::FPackageDirectory Directory;
		const auto Prefix = Durin::FByteView(Main).first(Summary.ValuesOffset);
		ASSERT_TRUE(Package::ReadPackageDirectory(Prefix, Main.size(), Bulk.size(), Path, Directory));
		ASSERT_EQ(Directory.Ranges.size(), 2u);
		EXPECT_TRUE(Directory.Tables.Exports.front().Properties.empty());
		EXPECT_TRUE(Directory.Tables.Exports.front().bUseClassDefaults);
		EXPECT_EQ(Directory.Tables.Metadata.CustomVersions, Fixture.Metadata.CustomVersions);
		EXPECT_EQ(Directory.Tables.Metadata.Summary.bCooked, Cooked);
		EXPECT_EQ(Directory.Ranges.back().Size, 2u);
		const auto& Uses = Directory.Ranges.front().Dependencies;
		ASSERT_EQ(Uses.size(), Cooked ? 1u : 2u);
		for (const auto& Use : Uses)
		{
			ASSERT_TRUE(Use.Target.IsImport());
			EXPECT_EQ(Directory.Tables.Imports.at(Use.Target.GetTableIndex()).ObjectPath, ObjectPath("/Game/depA.depA"));
			EXPECT_EQ(Use.Order, Package::EExportOrder::CreateSerialize);
			EXPECT_EQ(Use.Route.empty(), Cooked);
		}
		if (!Cooked)
		{
			ASSERT_EQ(Uses.back().Route.size(), 2u);
			EXPECT_EQ(Uses.back().Route.front().Kind, Package::EUseStep::Native);
			EXPECT_EQ(Uses.back().Route.back().Kind, Package::EUseStep::Element);
		}
		Package::FLinkerTables Loaded;
		ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Path, Loaded));
		ASSERT_EQ(Loaded.Exports.front().Properties.size(), 2u);
		EXPECT_EQ(Loaded.Exports.front().Properties.front().Provenance, Package::EPropertyProvenance::Explicit);
		EXPECT_TRUE(Loaded.Exports.front().Properties.back().bNative);
		Durin::FByteBuffer Again, Side;
		ASSERT_TRUE(Package::WritePackage(Loaded, Again, Side));
		EXPECT_EQ(Main, Again);
		if (Cooked)
		{
			// Turn the identity dependency into a Serialize/Serialize self-cycle.
			auto Cycle = Main;
			std::swap(Cycle[Summary.DependencyOffset + 1], Cycle[Summary.DependencyOffset + 3]);
			Cycle[Summary.DependencyOffset + 4] = std::byte{2}; // Export zero, zigzag encoded.
			Rehash(Cycle, Bulk);
			EXPECT_FALSE(Package::ReadPackageDirectory(Cycle, Cycle.size(), Bulk.size(), Path, Directory));
		}
		Main.back() ^= std::byte{1};
		EXPECT_TRUE(Package::ReadPackageDirectory(Prefix, Main.size(), Bulk.size(), Path, Directory));
		EXPECT_EQ(Package::ReadPackage(Main, Bulk, Path, Loaded).Failure, Package::EPackageReaderFailure::HashMismatch);
	}
}

TEST(FPackageFormatContractTests, NestedMapUsesKeepMemberOwnershipAndRejectDuplicateRoutes)
{
	auto Fixture = MakeReferenceFixture(false);
	auto& Tag = Fixture.Exports.front().Properties.front();
	const auto Record = FPropertyTypeName::TryIntern(EValueKind::Struct, "Example::Row");
	const auto Key = FPropertyTypeName::TryIntern(EValueKind::String);
	const Package::FPropertyTag Member{.DeclaringType = "Example::Row", .FieldName = "Child",
		.Type = Tag.Type, .Value = Tag.Value, .bNative = true};
	Tag.Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{Key, Record});
	Tag.Value = {.Elements = {{.Text = "B"}, {.Properties = {Member}}, {.Text = "A"}, {.Properties = {Member}}}};
	const auto& Path = Fixture.Metadata.PackagePath;
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FPackageDirectory Directory;
	ASSERT_TRUE(Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
	const auto& Range = Directory.Ranges.front();
	ASSERT_EQ(Range.Dependencies.size(), 1u);
	const auto& Route = Range.Dependencies.front().Route;
	ASSERT_EQ(Route.size(), 3u);
	EXPECT_EQ(Route[0].Kind, Package::EUseStep::Reflected);
	EXPECT_EQ(Route[1].Kind, Package::EUseStep::Value);
	EXPECT_EQ(Route[2].Kind, Package::EUseStep::Native);
	EXPECT_EQ(Directory.Tables.Names.at(Route[2].Name - 1), "Child");
	const auto Data = Durin::FByteView(Main).subspan(Range.Offset, Range.Size);
	EXPECT_TRUE(Range.Verify(Data));
	EXPECT_FALSE(Range.Verify(Data.first(Data.size() - 1)));
	Package::FLinkerTables Output;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Path, Output));

	// With two equal-sized field routes, copying one over the other must
	// fail before the reader sees any values.
	auto Alias = Tag;
	Alias.FieldName = "Other";
	Fixture.Exports.front().Properties.push_back(std::move(Alias));
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto Summary = ReadSummary(Main);
	const auto Start = Summary.DependencyOffset + 1;
	const auto Size = (Summary.ValuesOffset - Start - 1) / 2; // Empty child slice.
	ASSERT_EQ(Main[Start - 1], std::byte{2});
	std::copy_n(Main.begin() + Start, Size, Main.begin() + Start + Size);
	Rehash(Main, Bulk);
	EXPECT_FALSE(Package::ReadPackageDirectory(Main, Main.size(), Bulk.size(), Path, Directory));
	EXPECT_EQ(Directory.Ranges.front().Dependencies.size(), 1u);
}

TEST(FPackageReaderContractTests, DirectoryRejectsBrokenRangesAndReconcilesTargets)
{
	const auto Fixture = MakeReferenceFixture(false);
	const auto& Path = Fixture.Metadata.PackagePath;
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto Summary = ReadSummary(Main);
	Package::FPackageDirectory Directory;
	EXPECT_FALSE(Package::ReadPackageDirectory(Durin::FByteView(Main).first(Summary.ValuesOffset - 1),
		Main.size(), Bulk.size(), Path, Directory));
	// In this fixture each export has three single-byte indices and a 33-byte tail.
	const auto Second = Summary.DependencyOffset - 36;
	for (uint32 Offset : {Second + 8, Second + 12, Second + 16})
		for (uint32 Invalid : {0u, UINT32_MAX})
		{
			auto Bad = Main;
			Write<uint32>(Bad, Offset, Invalid);
			Rehash(Bad, Bulk);
			EXPECT_FALSE(Package::ReadPackageDirectory(Bad, Bad.size(), Bulk.size(), Path, Directory));
		}
	auto Bad = Main;
	Bad[Summary.DependencyOffset + 1] = std::byte{0};
	Rehash(Bad, Bulk);
	EXPECT_FALSE(Package::ReadPackageDirectory(Bad, Bad.size(), Bulk.size(), Path, Directory));
	// Change the valid reflected route to native without changing the value.
	Bad = Main;
	Bad[Summary.DependencyOffset + 3] = std::byte(uint8(Package::EUseStep::Native));
	Rehash(Bad, Bulk);
	ASSERT_TRUE(Package::ReadPackageDirectory(Bad, Bad.size(), Bulk.size(), Path, Directory));
	Package::FLinkerTables Output;
	EXPECT_EQ(Package::ReadPackage(Bad, Bulk, Path, Output).Reason, Package::EPackageReaderReason::Directory);
	EXPECT_TRUE(Output.Exports.empty());
}

TEST(FPackageReaderContractTests, LateValueTopologyAndBulkFailuresAreTypedAndAtomic)
{
	Package::FLinkerTables Sentinel;
	Sentinel.Metadata.PackagePath = PackagePath("/Game/Sentinel");
	Package::FPackageReaderResult Diagnostic;

	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	const Package::FLinkerTables Fixture = MakeFixture();
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const uint64 ValuesOffset = ReadSummary(Main).ValuesOffset;
	// Three single-byte ids and the flags precede the baseline.
	Main[ReadSummary(Main).ExportOffset + 7] = std::byte{2};
	Rehash(Main, Bulk);
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::InvalidValue);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");

	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	// Export header, Count property and External property tag precede the storage byte.
	const auto Storage = ValuesOffset + 1 + 5 + 4;
	ASSERT_EQ(Main[Storage], std::byte(uint8(Package::EBulkStorageKind::External)));
	Main[Storage] = std::byte{0xff};
	Rehash(Main, Bulk);
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::InvalidBulkData);
	EXPECT_EQ(Package::ValidatePackage(Main, Bulk, Fixture.Metadata.PackagePath, Sentinel.Metadata).Failure,
		Package::EPackageReaderFailure::InvalidBulkData);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");

	const Package::FLinkerTables ReferenceFixture = MakeReferenceFixture(false);
	ASSERT_TRUE(Package::WritePackage(ReferenceFixture, Main, Bulk));
	const uint64 ExportsOffset = ReadSummary(Main).ExportOffset;
	Main[static_cast<size_t>(ExportsOffset + 38)] = std::byte{4};
	Rehash(Main, Bulk);
	EXPECT_FALSE((Diagnostic = Package::ReadPackage(Main, Bulk, ReferenceFixture.Metadata.PackagePath, Sentinel)));
	EXPECT_EQ(Diagnostic.Failure, Package::EPackageReaderFailure::InvalidTopology);
	EXPECT_EQ(Sentinel.Metadata.PackagePath.ToString(), "/Game/Sentinel");
}

TEST(FPackageReaderContractTests, CustomVersionRecordsRejectInvalidFactsAndRetiredCapabilityFlags)
{
	auto Fixture = MakeFixture();
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const uint64 VersionsOffset = ReadSummary(Main).ImportOffset - 22;
	// One record follows the one-byte count: GUID, version, flags.
	EXPECT_EQ(Main[VersionsOffset + 21], std::byte{0});
	Main[VersionsOffset + 21] = std::byte{12};
	Rehash(Main, Bulk);
	Package::FLinkerTables Loaded;
	EXPECT_FALSE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	EXPECT_EQ(Loaded.Metadata.CustomVersions, Fixture.Metadata.CustomVersions);
	Write<uint32>(Main, VersionsOffset + 17, 0xffffffffu);
	Rehash(Main, Bulk);
	EXPECT_FALSE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	Fixture.Metadata.CustomVersions.front().Version = -1;
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
	Fixture.Metadata.CustomVersions.front().Version = 7;
	Fixture.Metadata.CustomVersions.push_back(Fixture.Metadata.CustomVersions.front());
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
}

TEST(FPackageWriterContractTests, SparseStructCarriesItsOwnTags)
{
	auto Fixture = MakeFixture();
	auto& Export = Fixture.Exports.front();
	Export.bUseClassDefaults = true;
	auto& Tag = Export.Properties.front();
	const auto Name = FPropertyTypeName::TryIntern(EValueKind::Name);
	Tag.Type = FPropertyTypeName::TryIntern(EValueKind::Struct, "Example::NamedPair");
	Tag.Value = {.Baseline = Durin::EArchiveStructBaseline::Parent, .Properties = {{
		.DeclaringType = "Example::NamedPair", .FieldName = "Label", .Type = Name,
		.Provenance = Package::EPropertyProvenance::Explicit, .Value = {.Text = "SparseLabel"}}}};

	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Decoded));
	const auto& Value = Decoded.Exports.front().Properties.front().Value;
	EXPECT_EQ(Value.Properties, Tag.Value.Properties);
	EXPECT_TRUE(Value.Elements.empty());
	Tag.Value.Properties.front().DeclaringType = "Example::WrongOwner";
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
}

TEST(FPackageWriterContractTests, NestedSoftReferencesAllowNullAndReportInvalidElement)
{
	auto Fixture = MakeFixture();
	auto& Labels = Fixture.Exports.front().Properties.back();
	Labels.Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0,
		std::array{Labels.Type.GetParameter(0), FPropertyTypeName::TryIntern(EValueKind::SoftReference)});
	Labels.Value.Elements = {{.Text = "z"}, {.Text = "/Game/Soft.Target"}, {.Text = "a"}, {}};
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Labels.Value.Elements[1].Text = "invalid";
	const auto Result = Package::WritePackage(Fixture, Main, Bulk);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.Reason, Package::EPackageWriterReason::InvalidSoftPath);
	EXPECT_EQ(Result.LogicalPath, "WriterFixture.Example::WriterAsset.Labels[1].Value");
}

TEST(FPackageWriterContractTests, WriterFailuresPreserveContextAndOutputs)
{
	Durin::FByteBuffer Main = Bytes({7}), Bulk = Bytes({8});
	auto Fixture = MakeFixture();
	Package::FPackageIndex Child;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(1, Child));
	Fixture.Exports.push_back({.ObjectName = "Child", .ClassName = "Example::Child", .Outer = Child});
	const auto Topology = Package::WritePackage(Fixture, Main, Bulk);
	ASSERT_FALSE(Topology);
	EXPECT_EQ(Topology.Reason, Package::EPackageWriterReason::UnresolvedTablePath);
	EXPECT_EQ(Topology.LogicalPath, "Exports[1]");
	EXPECT_EQ(Main, Bytes({7}));
	EXPECT_EQ(Bulk, Bytes({8}));

	Fixture = MakeFixture();
	auto& Labels = Fixture.Exports.front().Properties.back();
	Labels.Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0,
		std::array{FPropertyTypeName::TryIntern(EValueKind::I8), FPropertyTypeName::TryIntern(EValueKind::String)});
	Labels.Value.Elements[0].Signed = 128;
	const auto Key = Package::WritePackage(Fixture, Main, Bulk);
	ASSERT_FALSE(Key);
	EXPECT_EQ(Key.Reason, Package::EPackageWriterReason::CanonicalKeyRejected);
	EXPECT_EQ(Key.LogicalPath, "WriterFixture.Example::WriterAsset.Labels");
	Fixture = {};
	EXPECT_EQ(Main, Bytes({7}));
	EXPECT_EQ(Bulk, Bytes({8}));
}

TEST(FPackageReaderContractTests, CanonicalValidationPreservesOutput)
{
	auto Fixture = MakeFixture();
	Fixture.Exports.front().Properties.resize(1);
	Fixture.Exports.front().Properties.front().Type = FPropertyTypeName::TryIntern(EValueKind::I8);
	Fixture.Exports.front().Properties.front().Value.Signed = 64;
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto ValuesOffset = ReadSummary(Main).ValuesOffset;
	// One export and one scalar field: header, identities, provenance, tag, zigzag value.
	ASSERT_EQ(Main[ValuesOffset + 3], std::byte(uint8(EValueKind::I8) + 1));
	ASSERT_EQ(Main[ValuesOffset + 5], std::byte{0x80});
	ASSERT_EQ(Main[ValuesOffset + 6], std::byte{1});
	Main[ValuesOffset + 6] = std::byte{2}; // 128 is decodable but outside I8 storage.
	Rehash(Main, Bulk);
	Package::FLinkerTables Output;
	Output.Metadata.PackagePath = PackagePath("/Game/Sentinel");
	const auto Result = Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Output);
	ASSERT_FALSE(Result);
	EXPECT_EQ(Result.Reason, Package::EPackageReaderReason::ValueShape);
	EXPECT_EQ(Output.Metadata.PackagePath.ToString(), "/Game/Sentinel");
	Main.clear();
}

TEST(FPackageReaderContractTests, DigestAndNestedValueReasonsSurvivePropagation)
{
	auto Fixture = MakeFixture();
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Output;
	Output.Metadata.PackagePath = PackagePath("/Game/Sentinel");
	auto Corrupt = Main;
	Corrupt[48] ^= std::byte{1};
	const auto HeaderError = Package::ReadPackage(Corrupt, Bulk, Fixture.Metadata.PackagePath, Output);
	ASSERT_FALSE(HeaderError);
	EXPECT_EQ(HeaderError.Reason, Package::EPackageReaderReason::DigestMismatch);
	EXPECT_EQ(Output.Metadata.PackagePath.ToString(), "/Game/Sentinel");

	const auto ValuesOffset = ReadSummary(Main).ValuesOffset;
	Main[ValuesOffset + 3] = std::byte{0};
	Rehash(Main, Bulk);
	const auto Value = Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Output);
	ASSERT_FALSE(Value);
	EXPECT_EQ(Value.Reason, Package::EPackageReaderReason::ValueShape);
	EXPECT_EQ(Output.Metadata.PackagePath.ToString(), "/Game/Sentinel");
}

TEST(FPackageReaderContractTests, ResignedMutationsCannotBypassCanonicalValidation)
{
	std::array Fixtures{MakeFixture(), MakeAllKindsFixture(), MakeReferenceFixture(false)};
	Fixtures[0].Metadata.CustomVersions.push_back({.Guid = {1, 2, 3, 4}, .Version = 1});
	uint64 AcceptedFull = 0, AcceptedMetadata = 0;
	for (const auto& Fixture : Fixtures)
	{
		Durin::FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
		const auto Summary = ReadSummary(Main);
		for (uint64 Byte = Summary.SerializedSize; Byte < Main.size(); ++Byte)
			for (uint8 Replacement : {0u, 1u, 0x7fu, 0x80u, 0xffu})
			{
				if (Main[Byte] == std::byte{Replacement}) continue;
				auto Mutated = Main;
				Mutated[Byte] = std::byte{Replacement};
				Rehash(Mutated, Bulk);
				SCOPED_TRACE(std::format("byte={} value={}", Byte, Replacement));
				Package::FLinkerTables Decoded;
				Decoded.Metadata.PackagePath = PackagePath("/Game/Sentinel");
				Package::FPackageMetadata Validated;
				const auto Read = Package::ReadPackage(Mutated, Bulk, Fixture.Metadata.PackagePath, Decoded);
				ASSERT_EQ(Package::ValidatePackage(Mutated, Bulk, Fixture.Metadata.PackagePath, Validated).Succeeded(),
					Read.Succeeded());
				if (Read)
				{
					++AcceptedFull;
					Durin::FByteBuffer Rewritten, RewrittenBulk;
					ASSERT_TRUE(Package::WritePackage(Decoded, Rewritten, RewrittenBulk));
					// A changed name index can leave unused names. The writer drops them.
					if (Mutated != Rewritten)
					{
						Package::FLinkerTables Canonical;
						ASSERT_TRUE(Package::ReadPackage(Rewritten, RewrittenBulk, Fixture.Metadata.PackagePath, Canonical));
						ASSERT_EQ(Decoded.Exports, Canonical.Exports);
						ASSERT_EQ(Decoded.Imports, Canonical.Imports);
						// Removing unused names changes file offsets, not logical metadata.
						ASSERT_EQ(Decoded.Metadata.PackagePath, Canonical.Metadata.PackagePath);
						ASSERT_EQ(Decoded.Metadata.TopLevelAssets, Canonical.Metadata.TopLevelAssets);
						ASSERT_EQ(Decoded.Metadata.HardPackageDependencies, Canonical.Metadata.HardPackageDependencies);
						ASSERT_EQ(Decoded.Metadata.SoftPackageDependencies, Canonical.Metadata.SoftPackageDependencies);
						ASSERT_EQ(Decoded.Metadata.BuildPackageDependencies, Canonical.Metadata.BuildPackageDependencies);
						ASSERT_EQ(Decoded.Metadata.SearchableNames, Canonical.Metadata.SearchableNames);
						Durin::FByteBuffer Again, Sidecar;
						ASSERT_TRUE(Package::WritePackage(Canonical, Again, Sidecar));
						ASSERT_EQ(Rewritten, Again);
					}
					ASSERT_EQ(Bulk, RewrittenBulk);
				}
				else EXPECT_EQ(Decoded.Metadata.PackagePath.ToString(), "/Game/Sentinel");
				Package::FLinkerTables Metadata;
				Metadata.Metadata.PackagePath = PackagePath("/Game/Sentinel");
				const auto Prepared = Package::ReadPackageMetadata(Mutated, Bulk.size(), Fixture.Metadata.PackagePath, Metadata);
				Package::FPackageLoadImage Image;
				ASSERT_EQ(Image.Read(Mutated, Bulk.size(), Fixture.Metadata.PackagePath).Succeeded(), Prepared.Succeeded());
				if (Prepared)
				{
					++AcceptedMetadata;
					Package::FPackageMetadata Registry;
					ASSERT_TRUE(Package::ReadPackageRegistry(std::span(Mutated).first(Summary.ImportOffset),
						Mutated.size(), Bulk.size(), Fixture.Metadata.PackagePath, Registry));
				}
				else EXPECT_EQ(Metadata.Metadata.PackagePath.ToString(), "/Game/Sentinel");
			}
	}
	EXPECT_GT(AcceptedFull, 0u);
	EXPECT_GE(AcceptedMetadata, AcceptedFull);
}

TEST(FPackageWriterContractTests, RejectsInvalidProvenanceAndUnknownTypesBeforeEncoding)
{
	auto Fixture = MakeFixture();
	Durin::FByteBuffer Main = Bytes({1}), Bulk = Bytes({2});
	Fixture.Exports.front().Properties.front().Provenance = static_cast<Package::EPropertyProvenance>(3);
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
	EXPECT_EQ(Main, Bytes({1}));
	EXPECT_EQ(Bulk, Bytes({2}));
	Fixture = MakeAllKindsFixture();
	const auto Struct = std::ranges::find_if(Fixture.Exports.front().Properties,
		[](const auto& Field) { return Field.Type.GetKind() == EValueKind::Struct; });
	ASSERT_NE(Struct, Fixture.Exports.front().Properties.end());
	ASSERT_FALSE(Struct->Value.Properties.empty());
	Struct->Value.Properties.front().Provenance = static_cast<Package::EPropertyProvenance>(3);
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
	EXPECT_EQ(Main, Bytes({1}));
	EXPECT_EQ(Bulk, Bytes({2}));
}

TEST(FPackageFormatContractTests, TaggedValuesRoundTripWithoutSchemaOrTypeTables)
{
	auto Fixture = MakeAllKindsFixture();
	auto& Tags = Fixture.Exports.front().Properties;
	auto& Enum = *std::ranges::find(Tags, "Enum", &Package::FPropertyTag::FieldName);
	Enum.Type = FPropertyTypeName::TryIntern(EValueKind::Enum, "Example::Mode", uint64(EValueKind::I16));
	Enum.Value = {.Signed = -42};
	auto& Pair = *std::ranges::find(Tags, "Struct", &Package::FPropertyTag::FieldName);
	Pair.Type = FPropertyTypeName::TryIntern(EValueKind::Struct, "Example::Pair", 7);
	Pair.Value.Properties.back().Provenance = Package::EPropertyProvenance::Forced;
	std::ranges::reverse(Pair.Value.Properties);
	Durin::FByteBuffer Main, Bulk, Again, Sidecar;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Decoded));
	const auto& Loaded = Decoded.Exports.front().Properties;
	const auto Mode = std::ranges::find(Loaded, "Enum", &Package::FPropertyTag::FieldName);
	ASSERT_NE(Mode, Loaded.end());
	EXPECT_EQ(*Mode, Enum);
	const auto Struct = std::ranges::find(Loaded, "Struct", &Package::FPropertyTag::FieldName);
	ASSERT_NE(Struct, Loaded.end());
	EXPECT_EQ(Struct->Type, Pair.Type);
	std::ranges::reverse(Pair.Value.Properties);
	EXPECT_EQ(Struct->Value.Properties, Pair.Value.Properties);
	ASSERT_TRUE(Package::WritePackage(Decoded, Again, Sidecar));
	EXPECT_EQ(Main, Again);
	EXPECT_EQ(Bulk, Sidecar);
}

TEST(FPackageFormatContractTests, TaggedRegistryAndExternalBulkAgreeAcrossDiscoveryOrders)
{
	auto Fixture = MakeFixture();
	Durin::FByteBuffer Main, Bulk, Again, Sidecar;
	Package::FPackageMetadata Saved, Scanned;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk, &Saved));
	const auto Header = std::span(Main).first(ReadSummary(Main).ImportOffset);
	ASSERT_TRUE(Package::ReadPackageRegistry(Header, Main.size(), Bulk.size(), Fixture.Metadata.PackagePath, Scanned));
	EXPECT_EQ(Scanned, Saved);
	auto Shuffled = MakeFixture(true);
	ASSERT_TRUE(Package::WritePackage(Shuffled, Again, Sidecar));
	EXPECT_EQ(Main, Again);
	EXPECT_EQ(Bulk, Sidecar);
	Package::FLinkerTables Loaded;
	ASSERT_TRUE(Package::ReadPackageMetadata(Main, Bulk.size(), Fixture.Metadata.PackagePath, Loaded));
	EXPECT_EQ(Loaded.Metadata.CustomVersions, Fixture.Metadata.CustomVersions);
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	ASSERT_FALSE(Bulk.empty());
	Bulk.back() ^= std::byte{1};
	EXPECT_FALSE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	Bulk.pop_back();
	EXPECT_FALSE(Package::ReadPackageMetadata(Main, Bulk.size(), Fixture.Metadata.PackagePath, Loaded));
	Main.pop_back();
	EXPECT_FALSE(Package::ReadPackage(Main, Sidecar, Fixture.Metadata.PackagePath, Loaded));
}

#if DURIN_WITH_EDITORONLY_DATA
TEST(FPackageFormatContractTests, TaggedThumbnailDirectoryFollowsValues)
{
	auto Fixture = MakeFixture();
	Fixture.Thumbnails.emplace("WriterFixture", Durin::FObjectThumbnail{1, 1, {std::byte{55}}});
	Durin::FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	const auto Summary = ReadSummary(Main);
	EXPECT_GT(Summary.ThumbnailTableOffset, Summary.ValuesOffset);
	EXPECT_GT(Summary.ThumbnailImagesOffset, Summary.ThumbnailTableOffset);
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Decoded));
	EXPECT_EQ(Decoded.Thumbnails, Fixture.Thumbnails);
}
#endif

TEST(FPackageFormatContractTests, TaggedStructMapKeysUseCanonicalMemberOrder)
{
	auto Fixture = MakeFixture();
	auto& Tags = Fixture.Exports.front().Properties;
	Tags.resize(1);
	const auto Int = FPropertyTypeName::TryIntern(EValueKind::I32);
	const auto Key = FPropertyTypeName::TryIntern(EValueKind::Struct, "Pair");
	Tags.front().Type = FPropertyTypeName::TryIntern(EValueKind::Map, {}, 0, std::array{Key, Int});
	auto Pair = [&](int A, int B) {
		return Package::FSerializedValue{.Properties = {
			{.DeclaringType = "Pair", .FieldName = "B", .Type = Int, .Value = {.Signed = B}},
			{.DeclaringType = "Pair", .FieldName = "A", .Type = Int, .Value = {.Signed = A}}}};
	};
	Tags.front().Value = {.Elements = {Pair(1, 2), {.Signed = 3}, Pair(2, 1), {.Signed = 4}}};
	Durin::FByteBuffer Main, Bulk, Again, Sidecar;
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Decoded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Decoded));
	Package::FPackageMetadata Metadata;
	ASSERT_TRUE(Package::ValidatePackage(Main, Bulk, Fixture.Metadata.PackagePath, Metadata));
	ASSERT_TRUE(Package::WritePackage(Decoded, Again, Sidecar));
	EXPECT_EQ(Main, Again);
}

TEST(FPackageReaderContractTests, TaggedDecoderRejectsMalformedIdentitiesAndTypeTrees)
{
	auto Fixture = MakeFixture();
	Fixture.Metadata.CustomVersions.clear();
	auto& Tags = Fixture.Exports.front().Properties;
	Tags.resize(1);
	Tags.push_back(Tags.front());
	Durin::FByteBuffer Main, Bulk;
	EXPECT_FALSE(Package::WritePackage(Fixture, Main, Bulk));
	Tags.back().FieldName = "Other";
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	// One export, no custom versions, two single-byte scalar tags and values.
	const auto First = ReadSummary(Main).ValuesOffset + 1;
	ASSERT_EQ(Main.size(), First + 11); // Includes the empty native region.
	auto Reject = [&](size_t Index, std::byte Byte) {
		auto Bad = Main;
		Bad[First + Index] = Byte;
		Rehash(Bad, Bulk);
		Package::FLinkerTables Loaded;
		EXPECT_FALSE(Package::ReadPackage(Bad, Bulk, Fixture.Metadata.PackagePath, Loaded)) << Index;
	};
	Reject(0, std::byte{0});
	Reject(1, std::byte{127});
	Reject(2, std::byte{0});
	Reject(2, std::byte(uint8(EValueKind::Map) + 1)); // Missing both parameters.
	Reject(2, std::byte{0xff});
	Reject(3, std::byte{3});
	Reject(6, Main[First + 1]); // Duplicate name under the same owner.
	Tags.resize(1);
	auto& Tag = Tags.front();
	Tag.Value = {};
	for (int Level = 0; Level < 3; ++Level)
		Tag.Type = FPropertyTypeName::TryIntern(EValueKind::Array, {}, 0, std::array{Tag.Type});
	ASSERT_TRUE(Package::WritePackage(Fixture, Main, Bulk));
	Package::FLinkerTables Loaded;
	ASSERT_TRUE(Package::ReadPackage(Main, Bulk, Fixture.Metadata.PackagePath, Loaded));
	EXPECT_EQ(Loaded.Exports.front().Properties.front().Type, Tag.Type);
}

TEST(FPackageWriterTests, EncodingErrorConversionPreservesCauseAndOwnsContext)
{
	using namespace Durin;
	UnifiedError::FError Cause{{"TestCodec", "Rejected"}, "Codec rejected its input."};
	ObjectPackage::FPackageWriterResult Result{
		.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
		.LogicalPath = "Root.Settings", .Cause = Cause};
	auto Error = ObjectPackage::ToError(Result);
	Result.LogicalPath.clear();
	EXPECT_TRUE(Error.Is({"TestCodec", "Rejected"}));
	EXPECT_EQ(Error.GetMessage(), "Codec rejected its input.");
	ASSERT_FALSE(Error.GetContexts().empty());
	EXPECT_EQ(Error.GetContexts().back().Value, "Root.Settings");
	EXPECT_TRUE(Cause.GetContexts().empty());
	const auto Unsupported = ObjectPackage::ToError({
		.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
		.Reason = ObjectPackage::EPackageWriterReason::UnsupportedVersion});
	EXPECT_TRUE(Unsupported.Is({"PackageEncoding", "UnsupportedVersion"}));
}

TEST(FPackageFileSummaryTests, ReadsBoundedCatalogAndChecksSeparatePayloads)
{
	using Package::FPackageFileSummary;
	for (bool WithImages : {false, true})
	{
		Durin::FByteBuffer Main(FPackageFileSummary::SerializedSize);
		auto Append = [&](uint8 Marker) {
			const auto Offset = static_cast<uint32>(Main.size());
			Main.insert(Main.end(), 8, static_cast<std::byte>(Marker));
			return Offset;
		};
		FPackageFileSummary Saved;
		Append(1);
		Saved.AssetRegistryDataOffset = Append(2);
		Saved.ImportOffset = Append(3);
		Saved.ExportOffset = Append(4);
		Saved.DependencyOffset = Append(8);
		Saved.ValuesOffset = Append(5);
		Saved.ExportCount = 1;
		if (WithImages)
		{
			Saved.ThumbnailTableOffset = Append(6);
			Saved.ThumbnailImagesOffset = Append(7);
		}
		const auto Bulk = WithImages ? Bytes({1, 2, 3}) : Durin::FByteBuffer{};
		ASSERT_TRUE(Saved.Finalize(Main, Bulk));
		EXPECT_EQ(Read<uint32>(Main, 0), Package::DastPackageMagic);
		EXPECT_EQ(Read<uint32>(Main, 4), Package::DastFormatVersion);
		FPackageFileSummary Loaded;
		const Durin::FByteView Image(Main);
		ASSERT_TRUE(Loaded.Read(Image.first(FPackageFileSummary::SerializedSize), Main.size()));
		EXPECT_EQ(Loaded, Saved);
		EXPECT_EQ(Loaded.BulkDataSize, Bulk.size());
		EXPECT_EQ(Loaded.BulkDataHash, Bulk.empty() ? Durin::FXxHash128{} : Durin::FXxHash128::HashBuffer(Bulk));
		const auto Header = Image.first(Loaded.ImportOffset);
		EXPECT_TRUE(Loaded.VerifyHeader(Header));
		EXPECT_FALSE(Loaded.VerifyHeader(Header.first(Header.size() - 1)));
		Main[Loaded.AssetRegistryDataOffset] ^= std::byte{1};
		EXPECT_FALSE(Loaded.VerifyHeader(Header));
		EXPECT_TRUE(Loaded.VerifyDirectory(Main));
		Main[Loaded.AssetRegistryDataOffset] ^= std::byte{1};
		Main[Loaded.ValuesOffset] ^= std::byte{1};
		EXPECT_TRUE(Loaded.VerifyHeader(Header));
		EXPECT_TRUE(Loaded.VerifyDirectory(Main));
		EXPECT_FALSE(Loaded.VerifySavedHash(Main));
		Main[Loaded.DependencyOffset] ^= std::byte{1};
		EXPECT_FALSE(Loaded.VerifyDirectory(Main));
		if (WithImages)
		{
			const auto Table = Image.subspan(Loaded.ThumbnailTableOffset,
				Loaded.ThumbnailImagesOffset - Loaded.ThumbnailTableOffset);
			EXPECT_TRUE(Loaded.VerifyThumbnailTable(Table));
			Main[Loaded.ThumbnailTableOffset] ^= std::byte{1};
			EXPECT_FALSE(Loaded.VerifyThumbnailTable(Table));
		}
	}
}

TEST(FPackageFileSummaryTests, RejectsInvalidPrefixBeforeReadingTables)
{
	using Package::FPackageFileSummary;
	FPackageFileSummary Summary;
	Durin::FByteBuffer Main(160);
	Summary.AssetRegistryDataOffset = 137;
	Summary.ImportOffset = 138;
	Summary.ExportOffset = 140;
	Summary.ExportCount = 1;
	Summary.DependencyOffset = 145;
	Summary.ValuesOffset = 150;
	ASSERT_TRUE(Summary.Finalize(Main, {}));
	EXPECT_FALSE(Summary.Read(Durin::FByteView(Main).first(FPackageFileSummary::SerializedSize - 1), Main.size()));
	EXPECT_FALSE(Summary.Read(Main, Main.size() + 1));
	EXPECT_FALSE(Summary.Read(Main, Package::DastMaximumPackageBytes + 1));
	auto Reject = [&](uint32 Offset, uint32 Value) {
		auto Bad = Main;
		Write<uint32>(Bad, Offset, Value);
		return Summary.Read(Bad, Bad.size());
	};
	EXPECT_FALSE(Reject(0, 0));
	EXPECT_EQ(Reject(4, Package::DastFormatVersion + 1).Reason, Package::EPackageReaderReason::UnsupportedVersion);
	EXPECT_FALSE(Reject(12, 138)); // Registry overlaps Imports.
	EXPECT_FALSE(Reject(20, UINT32_MAX));
	EXPECT_FALSE(Reject(24, 160)); // Missing Values.
	EXPECT_FALSE(Reject(28, 155)); // Missing image offset.
	EXPECT_FALSE(Reject(32, 159)); // Missing thumbnail table.
	EXPECT_FALSE(Reject(36, Package::DastMaximumBulkBytes + 1));
	EXPECT_FALSE(Reject(40, Package::DastMaximumTableEntries + 1));
	ASSERT_TRUE(Summary.Read(Main, Main.size()));
	Summary.ExportOffset = Summary.ImportOffset;
	EXPECT_FALSE(Summary.Finalize(Main, {}));
}

TEST(PackageFiles, ResolvesMissingStemsAndOnlyRecognizesMainFiles)
{
	using namespace Durin;
	const std::filesystem::path Stem("Missing.Dir/Asset");
	const auto File = PackageFiles::Destination(Stem);
	EXPECT_EQ(File, "Missing.Dir/Asset.dasset");
	EXPECT_EQ(PackageFiles::Bulk(File), "Missing.Dir/Asset.dbulk");
	EXPECT_TRUE(PackageFiles::IsPackage(File));
	EXPECT_FALSE(PackageFiles::IsPackage(PackageFiles::Bulk(File)));
	EXPECT_FALSE(PackageFiles::IsPackage("Asset.dasset.tmp"));
	const auto Map = PackageFiles::Destination(Stem, EPackageExtension::Map);
	EXPECT_EQ(Map, "Missing.Dir/Asset.dmap");
	EXPECT_TRUE(PackageFiles::IsPackage(Map));
	EXPECT_EQ(PackageFiles::Alternate(Map), File);
	EXPECT_EQ(PackageFiles::Bulk(Map), PackageFiles::Bulk(File));
	EXPECT_TRUE(PackageFiles::Destination(Stem, EPackageExtension::Unspecified).empty());
	EXPECT_TRUE(PackageFiles::Destination({}).empty());
	const auto Invalid = PackageFiles::FindExisting({});
	ASSERT_FALSE(Invalid);
	EXPECT_EQ(Invalid.error(), std::errc::invalid_argument);
	const auto Missing = PackageFiles::FindExisting(Stem);
	ASSERT_FALSE(Missing);
	EXPECT_EQ(Missing.error(), std::errc::no_such_file_or_directory);
}
