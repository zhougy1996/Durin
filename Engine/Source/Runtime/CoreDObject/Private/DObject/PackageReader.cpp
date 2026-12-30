#include "DObject/AssetManagementSerialization.h"
#include "DObject/PackageContainer.h"
#include "PackageFormatInternal.h"
#include "DObject/PackageLoadImage.h"

#include "HAL/PlatformFile.h"
#include "Misc/PackageWriter.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::ObjectPackage
{
	using namespace Private;
	namespace
	{
		template<typename F>
		auto VisitThumbnails(FByteView Directory, uint64 ImageBytes, F&& Visit) -> bool
		{
			FBinaryReader Reader(Directory);
			uint64 Count = 0, NextOffset = 0;
			if (!Reader.ReadVarUInt(Count) || Count == 0 || Count > DastMaximumTableEntries) return false;
			std::string Previous;
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				std::string Name;
				uint32 Width = 0, Height = 0;
				uint64 Offset = 0, Size = 0;
				FXxHash128 Hash;
				if (!Reader.ReadString(Name, DastMaximumStringBytes) || !BytewiseLess(Previous, Name) || !IsValidUtf8(Name)
					|| !Reader.ReadU32(Width) || !Reader.ReadU32(Height) || !Reader.ReadU64(Offset)
					|| !Reader.ReadU64(Size) || !Reader.ReadHash128(Hash) || Offset != NextOffset || Size > ImageBytes - Offset
					|| (Width == 0) != (Size == 0) || (Height == 0) != (Size == 0)
					|| !Visit(Name, Width, Height, Offset, Size, Hash)) return false;
				NextOffset += Size;
				Previous = std::move(Name);
			}
			return Reader.IsAtEnd() && NextOffset == ImageBytes;
		}

		auto CapacityBytes(const auto& Items) -> uint64
		{
			return Items.capacity() * sizeof(typename std::decay_t<decltype(Items)>::value_type);
		}

		// Only direct storage. Children are counted as they enter their owning containers.
		auto ValueBytes(const FSerializedValue& Value) -> uint64
		{
			return Value.Text.capacity() + CapacityBytes(Value.Bytes) + CapacityBytes(Value.ComponentBits)
				+ CapacityBytes(Value.Elements) + CapacityBytes(Value.Properties);
		}

		auto TagBytes(const FPropertyTag& Tag) -> uint64
		{
			return Tag.DeclaringType.capacity() + Tag.FieldName.capacity() + ValueBytes(Tag.Value);
		}

		// The directory is already sorted, unique and bounded across the package.
		// Match aliases to the same slot and reject both extra and missing uses.
		struct FDependencyCheck
		{
			FDependencyPath Path;
			std::span<const FExportDependency> Expected;
			std::vector<bool> Seen;
			bool bUnexpected = false;

			auto Begin(bool bCooked, uint32 Source, std::span<const FExportDependency> Entries) -> void
			{
				Path.bCooked = bCooked;
				Path.Source = Source;
				Expected = Entries;
				Seen.assign(Entries.size(), false);
				bUnexpected = false;
			}

			auto Observe(FPackageIndex Target) -> void
			{
				if (!Path.SetTarget(Target)) return;
				const auto It = std::ranges::lower_bound(Expected, Path.Use);
				if (It == Expected.end() || *It != Path.Use) bUnexpected = true;
				else Seen[It - Expected.begin()] = true;
			}

			auto Matches() const -> bool
			{
				return !bUnexpected && std::ranges::find(Seen, false) == Seen.end();
			}
		};

		struct FValueReader
		{
			FByteView Bytes;
			uint64 Size;
			bool bAvailable;
			EExternalBulkPolicy Policy;
			std::vector<FPackageBulkDataEntry>* BulkEntries;
			bool bMaterialize;
			uint64* Retained;
			FDependencyCheck* Dependencies;
			uint64 Offset = 0;
			FExportData* Index = nullptr;
			uint32 RegionOffset = 0;
			bool bValidated = false;
			FByteView* InlinePayload = nullptr;

			auto OffsetOf(const FBinaryReader& Reader) const -> uint32
			{
				return RegionOffset + static_cast<uint32>(Reader.Tell());
			}

			auto AddField(std::vector<FPropertyTag>& Fields, FPropertyTag&& Tag) const -> void
			{
				Fields.push_back(std::move(Tag));
				if (bMaterialize && Retained) *Retained += TagBytes(Fields.back());
			}
		};

		auto Fail(FPackageReaderResult* Diagnostic, EPackageReaderFailure Failure,
			EPackageReaderReason Reason, std::string Path = {},
			std::string Message = {}, std::string Subject = {}) -> bool
		{
			if (Diagnostic) *Diagnostic = {Failure, std::move(Path), Reason, std::move(Message), std::move(Subject)};
			return false;
		}

		auto ReadNameId(FBinaryReader& Reader, const std::vector<std::string>& Names,
			uint32& Out, bool bNullable = false) -> bool
		{
			uint64 Id = 0;
			if (!Reader.ReadVarUInt(Id) || Id > Names.size() || (!bNullable && Id == 0)) return false;
			Out = static_cast<uint32>(Id);
			return true;
		}

		auto DecodeNames(FByteView Bytes,
			std::vector<std::string>& Out, FPackageReaderResult* Diagnostic, uint64* Retained) -> bool
		{
			FBinaryReader Reader(Bytes, {Bytes.size(), DastMaximumStringBytes});
			uint64 Count = 0;
			if (!Reader.ReadVarUInt(Count) || Count > Bytes.size() || Count > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
					EPackageReaderReason::NameTableHeader, "Names");
			std::vector<std::string> Names;
			Names.reserve(static_cast<size_t>(Count));
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				std::string Name;
				if (!Reader.ReadString(Name, DastMaximumStringBytes) || Name.empty() || !IsValidUtf8(Name)
					|| (!Names.empty() && !BytewiseLess(Names.back(), Name)))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical,
						EPackageReaderReason::NonCanonicalNames,
						"Names[" + std::to_string(Index) + "]");
				Names.push_back(std::move(Name));
				if (Retained) *Retained += Names.back().capacity();
			}
			if (!Reader.IsAtEnd()) return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
				EPackageReaderReason::NameTableTrailing, "Names");
			Out = std::move(Names);
			return true;
		}

		auto DecodeImports(FByteView Bytes, const std::vector<std::string>& Names, std::vector<FPackageImport>& Out,
			FPackageReaderResult* Diagnostic, uint64* Retained) -> bool
		{
			FBinaryReader Reader(Bytes, {Bytes.size(), DastMaximumStringBytes});
			uint64 Count = 0;
			if (!Reader.ReadVarUInt(Count) || Count > Bytes.size() || Count > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
					EPackageReaderReason::ImportTableHeader, "Imports");
			std::vector<FPackageImport> Imports;
			Imports.reserve(static_cast<size_t>(Count));
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				uint32 PackageId = 0, ObjectId = 0, ClassId = 0;
				int64 Outer = 0;
				FPackageIndex OuterIndex;
				if (!ReadNameId(Reader, Names, PackageId) || !ReadNameId(Reader, Names, ObjectId, true)
					|| !ReadNameId(Reader, Names, ClassId, true) || !Reader.ReadVarInt(Outer)
					|| !FPackageIndex::TryFromRaw(Outer, OuterIndex))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
						EPackageReaderReason::ImportRecord, "Imports[" + std::to_string(Index) + "]");
				FSoftObjectPath ObjectPath;
				if (ObjectId != 0 || !OuterIndex.IsNull()
					|| !FSoftObjectPath::TryCreateSerializedReference(Names[PackageId - 1], ObjectPath)
					|| ObjectPath.IsPackage())
				{
					return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
						EPackageReaderReason::ImportPath,
						"Imports[" + std::to_string(Index) + "]");
				}
				if (!Imports.empty() && !BytewiseLess(Imports.back().ObjectPath.ToString(), ObjectPath.ToString()))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, "Imports");
				Imports.push_back({.ObjectPath = std::move(ObjectPath),
					.ClassName = ClassId ? Names[ClassId - 1] : std::string{},
					.Outer = OuterIndex});
				if (Retained) *Retained += Imports.back().ClassName.capacity();
			}
			if (!Reader.IsAtEnd()) return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
				EPackageReaderReason::ImportTableTrailing, "Imports");
			Out = std::move(Imports);
			return true;
		}

		auto ReadVersions(FBinaryReader& Reader,
			std::vector<FCustomVersion>& Versions, FPackageReaderResult* Diagnostic) -> bool
		{
			uint64 VersionCount = 0;
			if (!Reader.ReadVarUInt(VersionCount) || VersionCount > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
					EPackageReaderReason::CustomVersionRecord, "CustomVersions");
			for (uint64 Index = 0; Index < VersionCount; ++Index)
			{
				FCustomVersion Custom;
				uint8 Flags = 0;
				uint32 Value = 0;
				if (!Reader.ReadGuid(Custom.Guid) || !Reader.ReadU32(Value)
					|| !Custom.Guid.IsValid() || Value > static_cast<uint32>(std::numeric_limits<int32>::max())
					|| (!Versions.empty() && !(std::tie(Versions.back().Guid.A, Versions.back().Guid.B, Versions.back().Guid.C, Versions.back().Guid.D)
						< std::tie(Custom.Guid.A, Custom.Guid.B, Custom.Guid.C, Custom.Guid.D)))
					|| !Reader.ReadU8(Flags) || Flags != 0)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
						EPackageReaderReason::CustomVersionRecord, "CustomVersions");
				Custom.Version = static_cast<int32>(Value);

				Versions.push_back(Custom);
			}
			return true;
		}

		auto DecodeRegistry(FByteView Bytes,
			const std::vector<std::string>& Names, const FPackagePath& PackagePath,
			FPackageMetadata& Registry,
			FPackageReaderResult* Diagnostic, uint64* Retained) -> bool
		{
			if (!PackagePath.IsValid()
				|| !std::ranges::binary_search(Names, PackagePath.GetView(), BytewiseLess))
				return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry,
					EPackageReaderReason::MissingPackageIdentity,
					"Registry.PackagePath");
			FBinaryReader Reader(Bytes);
			const uint32 ExportCount = Registry.Summary.ExportCount;
			uint64 AssetCount = 0;
			if (!Reader.ReadVarUInt(AssetCount) || AssetCount > ExportCount)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry,
					EPackageReaderReason::RegistryIdentity, "Registry");
			Registry.PackagePath = PackagePath;
			std::unordered_set<uint32> ExportIds;
			std::string PreviousPath;
			for (uint64 Index = 0; Index < AssetCount; ++Index)
			{
				uint64 ExportId = 0;
				FPackageIndex Export;
				uint32 PathId = 0, ClassId = 0, RedirectId = 0;
				if (!Reader.ReadVarUInt(ExportId) || ExportId == 0 || ExportId > ExportCount
					|| !FPackageIndex::TryExport(ExportId - 1, Export)
					|| !ReadNameId(Reader, Names, PathId)
					|| !ReadNameId(Reader, Names, ClassId)
					|| !ReadNameId(Reader, Names, RedirectId, true)
					|| !ExportIds.insert(static_cast<uint32>(ExportId)).second)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry,
						EPackageReaderReason::TopLevelRecord,
						"Registry.TopLevelAssets[" + std::to_string(Index) + "]");
				FTopLevelAssetPath AssetPath;
				FSoftObjectPath RedirectDestination;
				const std::string PackagePrefix = PackagePath.ToString() + ".";
				const std::string_view SerializedAssetPath = Names[PathId - 1];
				const std::string_view AssetName = SerializedAssetPath.starts_with(PackagePrefix)
					? SerializedAssetPath.substr(PackagePrefix.size()) : std::string_view{};
				if (AssetName.empty() || AssetName.find_first_of(".:") != std::string_view::npos
					|| !FTopLevelAssetPath::TryCreate(PackagePath, AssetName, AssetPath))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical,
						EPackageReaderReason::TopLevelPath,
						"Registry.TopLevelAssets[" + std::to_string(Index) + "]", {}, Names[PathId - 1]);
				if (!PreviousPath.empty() && !BytewiseLess(PreviousPath, AssetPath.ToString()))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical,
						EPackageReaderReason::TopLevelOrder,
						"Registry.TopLevelAssets[" + std::to_string(Index) + "]");
				if (RedirectId && (!FSoftObjectPath::TryCreateSerializedReference(
					Names[RedirectId - 1], RedirectDestination) || RedirectDestination.IsPackage()))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical,
						EPackageReaderReason::RedirectPath,
						"Registry.TopLevelAssets[" + std::to_string(Index) + "]");
				PreviousPath = AssetPath.ToString();
				Registry.TopLevelAssets.push_back({
					.Export = Export,
					.AssetPath = std::move(AssetPath),
					.AssetClassName = Names[ClassId - 1],
					.RedirectDestination = std::move(RedirectDestination)});
				auto& Asset = Registry.TopLevelAssets.back();
				if (!ReadAssetManagementMetadata(Reader, Asset.PrimaryAssetId, Asset.AssetBundleData)
					|| !ReadAssetRegistryTags(Reader, Asset.TagsAndValues))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry, EPackageReaderReason::TopLevelRecord, "Registry.ManagementMetadata");
			}
			for (uint32 ListIndex = 0; ListIndex < 5u; ++ListIndex)
			{
				uint64 Count = 0;
				if (!Reader.ReadVarUInt(Count) || Count > DastMaximumTableEntries)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry,
						EPackageReaderReason::RegistryListCount, "Registry");
				uint32 Previous = 0;
				for (uint64 Index = 0; Index < Count; ++Index)
				{
					uint32 Id = 0;
					if (!ReadNameId(Reader, Names, Id) || Id <= Previous)
						return Fail(Diagnostic, EPackageReaderFailure::NonCanonical,
							EPackageReaderReason::RegistryListOrder, "Registry");
					Previous = Id;
					if (ListIndex == 4 || ListIndex == 2)
					{
						auto& List = ListIndex == 4 ? Registry.ExportClasses : Registry.SearchableNames;
						List.push_back(Names[Id - 1]);
						if (Retained) *Retained += List.back().capacity();
					}
					else
					{
						FPackagePath Path;
						if (!FPackagePath::TryCreateSerializedReference(Names[Id - 1], Path))
							return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry,
								EPackageReaderReason::DependencyPath, "Registry");
						(ListIndex == 0 ? Registry.HardPackageDependencies
							: ListIndex == 1 ? Registry.SoftPackageDependencies : Registry.BuildPackageDependencies).push_back(std::move(Path));
					}
				}
			}
			if (!ReadVersions(Reader, Registry.CustomVersions, Diagnostic)) return false;
			if (Registry.ExportClasses.size() > Registry.Summary.ExportCount || !Reader.IsAtEnd())
				return Fail(Diagnostic, EPackageReaderFailure::InvalidRegistry, EPackageReaderReason::RegistryIdentity, "Registry");
			return true;
		}

		auto DecodeExports(FByteView Bytes, uint32 Count, const std::vector<std::string>& Names, std::vector<FPackageExport>& Out,
			std::vector<FExportRange>& Ranges, std::vector<uint32>& Starts,
			FPackageReaderResult* Diagnostic) -> bool
		{
			FBinaryReader Reader(Bytes);
			std::vector<FPackageExport> Exports;
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				uint32 ObjectId = 0, ClassId = 0;
				int64 Outer = 0;
				FPackageIndex OuterIndex;
				uint32 Flags = 0;
				if (!ReadNameId(Reader, Names, ObjectId) || !ReadNameId(Reader, Names, ClassId)
					|| !Reader.ReadVarInt(Outer) || !FPackageIndex::TryFromRaw(Outer, OuterIndex)
					|| !Reader.ReadU32(Flags))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
						EPackageReaderReason::ExportRecord, "Exports[" + std::to_string(Index) + "]");
				if (Flags & ~static_cast<uint32>(PackageLoadFlags))
					return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, "Exports.ObjectFlags");
				uint8 Baseline = 0;
				if (!Reader.ReadU8(Baseline) || Baseline > 1)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ExportBaseline, "Exports");
				auto& Range = Ranges.emplace_back();
				if (!Reader.ReadU32(Starts.emplace_back()) || !Reader.ReadU32(Range.Offset)
					|| !Reader.ReadU32(Range.ReflectedBytes) || !Reader.ReadHash128(Range.Hash)) return false;
				Exports.push_back({.ObjectName = Names[ObjectId - 1], .ClassName = Names[ClassId - 1],
					.Outer = OuterIndex, .bUseClassDefaults = Baseline != 0, .ObjectFlags = static_cast<EObjectFlags>(Flags) & PackageLoadFlags});
			}
			if (!Reader.IsAtEnd()) return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
				EPackageReaderReason::ExportTableTrailing, "Exports");
			Out = std::move(Exports);
			return true;
		}


		auto ReadTaggedType(FBinaryReader& Reader, const std::vector<std::string>& Names, uint64& Remaining, uint32 Depth = 0) -> FPropertyTypeName
		{
			uint8 Header = 0;
			if (Depth > DastMaximumValueDepth || !Remaining || !Reader.ReadU8(Header)) return {};
			--Remaining;
			const uint8 Code = Header & TypeKindMask;
			const uint32 Count = Header >> 6;
			if (!Code || Code > static_cast<uint8>(EValueKind::BulkData) + 1 || Count > 2) return {};
			const auto Kind = static_cast<EValueKind>(Code - 1);
			uint32 NameId = 0;
			uint64 Number = 0;
			if (HasTypeName(Kind) && !ReadNameId(Reader, Names, NameId, true)) return {};
			if (HasTypeNumber(Kind) && !Reader.ReadVarUInt(Number)) return {};
			std::array<FPropertyTypeName, 2> Children;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				Children[Index] = ReadTaggedType(Reader, Names, Remaining, Depth + 1);
				if (Children[Index].IsEmpty()) return {};
			}
			return FPropertyTypeName::TryIntern(Kind, NameId ? std::string_view(Names[NameId - 1]) : std::string_view{},
				Number, std::span(Children).first(Count));
		}

		auto ReadTag(FBinaryReader& Reader, const std::vector<std::string>& Names, std::pair<uint32, uint32>& Previous, FPropertyTag& Tag) -> bool
		{
			uint32 Owner = 0, Name = 0;
			if (!ReadNameId(Reader, Names, Owner) || !ReadNameId(Reader, Names, Name)
				|| std::pair{Owner, Name} <= Previous) return false;
			Previous = {Owner, Name};
			uint64 Remaining = DastMaximumTableEntries;
			Tag.Type = ReadTaggedType(Reader, Names, Remaining);
			if (Tag.Type.IsEmpty()) return false;
			Tag.DeclaringType = Names[Owner - 1];
			Tag.FieldName = Names[Name - 1];
			return true;
		}

		auto ReadField(FBinaryReader& Reader, FValueReader& State, const FLinkerTables& Linker,
			FPropertyTag& Tag, std::pair<uint32, uint32> Names, bool bKeep, uint32 Depth,
			FPackageReaderResult* Diagnostic, const std::string& Path, bool bAllowBaseline, bool bAllowTypeDefault) -> bool;

		auto ReadValue(FBinaryReader& Reader, FValueReader& State, const FLinkerTables& Linker, FPropertyTypeName Type,
			FSerializedValue& Value, bool bKeep, uint32 Depth,
			FPackageReaderResult* Diagnostic, const std::string& Path,
			bool bAllowBaseline = false, bool bAllowTypeDefault = false, bool bMapKey = false, uint32 ParentField = 0) -> bool
		{
			const auto& Names = Linker.Names;
			if (Depth > DastMaximumValueDepth) return Fail(Diagnostic,
				EPackageReaderFailure::LimitExceeded, EPackageReaderReason::ValueDepth, Path);
			switch (Type.GetKind())
			{
			case EValueKind::Bool:
			{ uint8 V = 0; if (!Reader.ReadU8(V) || V > 1) return false; Value.Bool = V != 0; break; }
			case EValueKind::I8: case EValueKind::I16: case EValueKind::I32: case EValueKind::I64:
				if (!Reader.ReadVarInt(Value.Signed) || !SignedFits(Type.GetKind(), Value.Signed))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path); break;
			case EValueKind::U8: case EValueKind::U16: case EValueKind::U32: case EValueKind::U64:
				if (!Reader.ReadVarUInt(Value.Unsigned) || !UnsignedFits(Type.GetKind(), Value.Unsigned))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path); break;
			case EValueKind::F32:
			{ uint32 V = 0; if (!Reader.ReadU32(V)) return false;
				if (V != CanonicalFloat32(V)) return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, Path); Value.FloatingBits = V; break; }
			case EValueKind::F64:
				if (!Reader.ReadU64(Value.FloatingBits)) return false;
				if (Value.FloatingBits != CanonicalFloat64(Value.FloatingBits)) return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, Path); break;
			case EValueKind::String:
				if (!Reader.ReadString(Value.Text, DastMaximumStringBytes) || !IsValidUtf8(Value.Text)) return false;
				break;
			case EValueKind::Name:
			{
				uint32 NameId = 0;
				uint64 Number = 0;
				if (!ReadNameId(Reader, Names, NameId) || !Reader.ReadVarUInt(Number)
					|| Number > std::numeric_limits<uint32>::max()) return false;
				Value.Text = Names[NameId - 1]; Value.NameNumber = static_cast<uint32>(Number); break;
			}
			case EValueKind::Guid: if (!Reader.ReadGuid(Value.Guid)) return false; break;
			case EValueKind::Enum:
				if (Type.GetNumericParameter() >= uint64(EValueKind::I8) && Type.GetNumericParameter() <= uint64(EValueKind::I64))
				{ if (!Reader.ReadVarInt(Value.Signed) || !SignedFits(static_cast<EValueKind>(Type.GetNumericParameter()), Value.Signed))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path); }
				else if (!Reader.ReadVarUInt(Value.Unsigned) || !UnsignedFits(static_cast<EValueKind>(Type.GetNumericParameter()), Value.Unsigned))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
				break;
			case EValueKind::Intrinsic:
			{
				const auto Layout = Type.GetNumericParameter();
				uint64 Count = 0;
				const uint64 Expected = Layout == 1 ? 2 : Layout == 2 ? 3 : Layout == 5 ? 10 : 4;
				if (!Reader.ReadVarUInt(Count) || Count != Expected)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
				for (uint64 Index = 0; Index < Count; ++Index)
				{
					uint64 Bits = 0;
					if (Layout == 6) { uint32 Narrow = 0; if (!Reader.ReadU32(Narrow)) return false; Bits = Narrow; }
					else if (!Reader.ReadU64(Bits)) return false;
					if ((Layout == 6 && Bits != CanonicalFloat32(static_cast<uint32>(Bits)))
						|| (Layout != 6 && Bits != CanonicalFloat64(Bits)))
						return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, Path);
					if (bKeep) Value.ComponentBits.push_back(Bits);
				}
				break;
			}
			case EValueKind::Struct:
			{
				uint64 Count = 0;
				const auto Start = State.OffsetOf(Reader);
				uint8 Baseline = 0;
				if (!Reader.ReadU8(Baseline) || Baseline > 2)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::StructBaseline, Path);
				Value.Baseline = static_cast<EArchiveStructBaseline>(Baseline);
				if ((Value.Baseline == EArchiveStructBaseline::Parent && !bAllowBaseline)
					|| (Value.Baseline == EArchiveStructBaseline::TypeDefault && !bAllowTypeDefault))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::StructBaseline, Path);
				if (!Reader.ReadVarUInt(Count) || Count > DastMaximumTableEntries) return false;
				const auto Record = State.Index ? State.Index->Records.size() : 0;
				if (State.Index && Count)
					State.Index->Records.push_back({Start, 0, static_cast<uint32>(Count), ParentField, bMapKey});
				std::pair<uint32, uint32> Previous{};
				for (uint64 Index = 0; Index < Count; ++Index)
				{
					FPropertyTag Tag;
					if (!ReadTag(Reader, Names, Previous, Tag) || Tag.DeclaringType != Type.GetQualifiedName())
						return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
					uint8 Provenance = 0;
					if (!Reader.ReadU8(Provenance)) return false;
					Tag.bNative = (Provenance & 0x80) != 0;
					if (State.Dependencies) State.Dependencies->Path.Field(Depth + 1, Tag, Previous.first, Previous.second);
					Provenance &= 0x7f;
					if (Provenance > uint8(EPropertyProvenance::Forced))
						return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
					Tag.Provenance = static_cast<EPropertyProvenance>(Provenance);
					const bool bInherited = Value.Baseline != EArchiveStructBaseline::Complete && Provenance != uint8(EPropertyProvenance::Forced);
					if (!ReadField(Reader, State, Linker, Tag, Previous, bKeep, Depth + 1,
						Diagnostic, Path + "." + Tag.FieldName, bInherited, bAllowTypeDefault && bInherited)) return false;
					if (bKeep) State.AddField(Value.Properties, std::move(Tag));
				}
				if (State.Index && Count) State.Index->Records[Record].End = State.OffsetOf(Reader);
				break;
			}
			case EValueKind::FixedArray:
			case EValueKind::Array:
			case EValueKind::Map:
			{
				uint64 Count = 0;
				if (!Reader.ReadVarUInt(Count) || Count > DastMaximumContainerElements
					|| (Type.GetKind() == EValueKind::FixedArray && Count != Type.GetNumericParameter())) return false;
				const auto Types = Type.GetParameters();
				const bool Map = Type.GetKind() == EValueKind::Map;
				const FContainerLayout Layout(Type);
				if (Layout.IsPacked())
				{
					// Every scalar consumes at least one byte on the wire.
					if (Count * Types.size() > Reader.GetRemainingBytes()) return false;
					if (bKeep) Value.Bytes.resize(Count * Layout.GetStride());
				}
				FCanonicalMapKeyWriter PreviousKey, Key;
				FSerializedValue Scalar;
				std::optional<FSerializedValue> Scratch;
				for (size_t Index = 0; Index < Count; ++Index)
				{
					for (size_t Side = 0; Side < Types.size(); ++Side)
					{
						const bool bKey = Map && Side == 0;
						// Canonical comparison needs the current key even during validation.
						auto& Child = Layout.IsPacked() ? Scalar
							: (bKeep ? Value.Elements.emplace_back() : Scratch.emplace());
						if (Layout.IsPacked())
						{
							if (!ReadValue(Reader, State, Linker, Types[Side], Child, bKeep || bKey, Depth + 1, Diagnostic, Path))
							{
								if (Diagnostic) Diagnostic->LogicalPath = Path + "[" + std::to_string(Index) + "]";
								return false;
							}
						}
						else
						{
							if (State.Dependencies) State.Dependencies->Path.Element(Depth + 1, Map, Side);
							if (!ReadValue(Reader, State, Linker, Types[Side], Child, bKeep || bKey, Depth + 1, Diagnostic,
								Path + "[" + std::to_string(Index) + "]", false, bAllowTypeDefault && !bKey, bMapKey || bKey, ParentField)) return false;
						}
						if (bKeep && Layout.IsPacked()) Layout.StoreScalar(Value.Bytes, Index, Side, Child);
						else if (State.bMaterialize && State.Retained) *State.Retained += ValueBytes(Child);
						if (bKey)
						{
							Key.Reset();
							if (!AppendCanonicalMapKey(Types[0], Child, Key)
								|| (Index && CompareKeyTokens(PreviousKey.GetBytes(), Key.GetBytes()) >= 0))
								return Fail(Diagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, Path);
							std::swap(PreviousKey, Key);
						}
					}
				}
				break;
			}
			case EValueKind::HardReference:
			{
				int64 Raw = 0;
				if (!Reader.ReadVarInt(Raw) || !FPackageIndex::TryFromRaw(Raw, Value.Reference)) return false;
				if ((Value.Reference.IsExport() && Value.Reference.GetTableIndex() >= Linker.Exports.size())
					|| (Value.Reference.IsImport() && Value.Reference.GetTableIndex() >= Linker.Imports.size()))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidIndex, EPackageReaderReason::PropertyValue, Path);
				if (State.Dependencies) State.Dependencies->Observe(Value.Reference);
				break;
			}
			case EValueKind::SoftReference:
			{ uint32 NameId = 0; if (!ReadNameId(Reader, Names, NameId, true)) return false;
				if (NameId) { Value.Text = Names[NameId - 1]; FSoftObjectPath ObjectPath;
					if (!FSoftObjectPath::TryCreateSerializedReference(Value.Text, ObjectPath)) return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::PropertyValue, Path); } break; }
			case EValueKind::Byte:
			{ uint8 V = 0; if (!Reader.ReadU8(V)) return false; Value.Unsigned = V; break; }
			case EValueKind::Bytes:
			{
				uint64 Count = 0; FByteView Bytes;
				if (!Reader.ReadVarUInt(Count) || Count > DastMaximumPackageBytes
					|| !Reader.ReadRegion(Bytes, Count, DastMaximumPackageBytes)) return false;
				if (State.InlinePayload) *State.InlinePayload = Bytes;
				else if (bKeep) Value.Bytes.assign(Bytes.begin(), Bytes.end());
				break;
			}
			case EValueKind::BulkData:
			{
				uint8 Storage = 0;
				uint64 Size = 0;
				FXxHash128 Hash;
				if (!Reader.ReadU8(Storage) || !Reader.ReadU64(Size) || Size > DastMaximumBulkBytes
					|| !Reader.ReadU32(Value.BulkElementSize) || !Value.BulkElementSize || Size % Value.BulkElementSize
					|| !Reader.ReadU32(Value.BulkAlignment) || !Value.BulkAlignment || Value.BulkAlignment > 4096
					|| (Value.BulkAlignment & (Value.BulkAlignment - 1)) || !Reader.ReadHash128(Hash))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkDescriptor, Path);
				Value.BulkStorage = static_cast<EBulkStorageKind>(Storage);
				Value.BulkContentHash = Hash;
				FByteView Payload;
				if (Value.BulkStorage == EBulkStorageKind::Inline)
				{
					if (!Reader.ReadRegion(Payload, Size, DastMaximumBulkBytes))
						return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkRange, Path);
				}
				else if (Value.BulkStorage == EBulkStorageKind::External)
				{
					const uint64 Mask = Value.BulkAlignment - 1;
					if (!Reader.ReadU64(Value.BulkOffset) || State.Offset > std::numeric_limits<uint64>::max() - Mask
						|| (!State.bValidated && Value.BulkOffset != ((State.Offset + Mask) & ~Mask))
						|| Value.BulkOffset > State.Size || Size > State.Size - Value.BulkOffset)
						return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkRange, Path);
					const uint64 Previous = State.Offset;
					State.Offset = Value.BulkOffset + Size;
					if (State.Policy == EExternalBulkPolicy::ValidateOnly)
					{
						Value.BulkStoredSize = Size;
						Value.bBulkPayloadAvailable = false;
					}
					if (State.bAvailable)
					{
						if (!std::ranges::all_of(State.Bytes.subspan(Previous, Value.BulkOffset - Previous),
							[](std::byte Byte) { return Byte == std::byte{0}; }))
							return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkRange, Path);
						Payload = State.Bytes.subspan(Value.BulkOffset, Size);
					}
				}
				else return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkDescriptor, Path);
				const bool bExternal = Value.BulkStorage == EBulkStorageKind::External;
				if (State.BulkEntries)
					State.BulkEntries->push_back({
						.FieldIndex = State.BulkEntries->size() + 1,
						.Placement = bExternal ? EPackageBulkDataPlacement::External : EPackageBulkDataPlacement::Inline,
						.LogicalSize = Size, .StoredSize = Size,
						.SegmentOffset = Value.BulkOffset, .Alignment = Value.BulkAlignment, .ContentId = Hash});
				if (bExternal && !State.bAvailable) break;
				if (!State.bValidated && FXxHash128::HashBuffer(Payload) != Hash)
					return Fail(Diagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::BulkHash, Path);
				if (State.InlinePayload) *State.InlinePayload = Payload;
				else if (bKeep && Value.bBulkPayloadAvailable) Value.Bytes.assign(Payload.begin(), Payload.end());
				break;
			}
			}
			return true;
		}

		auto ReadField(FBinaryReader& Reader, FValueReader& State, const FLinkerTables& Linker,
			FPropertyTag& Tag, std::pair<uint32, uint32> Names, bool bKeep, uint32 Depth,
			FPackageReaderResult* Diagnostic, const std::string& Path, bool bAllowBaseline, bool bAllowTypeDefault) -> bool
		{
			const auto Field = State.Index ? static_cast<uint32>(State.Index->Fields.size()) : 0;
			if (State.Index) State.Index->Fields.push_back({Names.first, Names.second, Tag.Type, State.OffsetOf(Reader)});
			return ReadValue(Reader, State, Linker, Tag.Type, Tag.Value, bKeep, Depth, Diagnostic, Path,
				bAllowBaseline, bAllowTypeDefault, false, Field);
		}

		auto ReadRoute(FBinaryReader& Reader, const std::vector<std::string>& Names, FExportDependency& Use) -> bool
		{
			uint64 Count = 0;
			if (!Reader.ReadVarUInt(Count) || !Count || Count > DastMaximumValueDepth + 1) return false;
			FPropertyTypeName Type;
			for (uint64 I = 0; I < Count; ++I)
			{
				uint8 Kind = 0;
				if (!Reader.ReadU8(Kind) || Kind > uint8(EUseStep::Value)) return false;
				FUseStep Step{static_cast<EUseStep>(Kind)};
				if (Step.Kind == EUseStep::Native || Step.Kind == EUseStep::Reflected)
				{
					if (!ReadNameId(Reader, Names, Step.Owner) || !ReadNameId(Reader, Names, Step.Name)
						|| (I && (Type.GetKind() != EValueKind::Struct || Type.GetQualifiedName() != Names[Step.Owner - 1])))
						return false;
					uint64 Budget = DastMaximumTableEntries;
					Step.Type = ReadTaggedType(Reader, Names, Budget);
					if (Step.Type.IsEmpty()) return false;
					Type = Step.Type;
				}
				else
				{
					if (!I) return false;
					const auto Parent = Type.GetKind();
					if (Step.Kind == EUseStep::Element
						? Parent != EValueKind::Array && Parent != EValueKind::FixedArray
						: Parent != EValueKind::Map) return false;
					Type = Type.GetParameter(Step.Kind == EUseStep::Value ? 1 : 0);
				}
				Use.Route.push_back(Step);
			}
			return Type.GetKind() == EValueKind::HardReference;
		}

		auto DecodeDependencies(FByteView Bytes, const FLinkerTables& Tables, uint32 Source,
			uint64& Remaining, std::vector<FExportDependency>& Out) -> bool
		{
			FBinaryReader Reader(Bytes);
			const bool Cooked = Tables.Metadata.Summary.bCooked;
			std::array<uint64, 4> Counts{};
			for (uint32 Group = 0; Group < Counts.size(); ++Group)
			{
				if (!Cooked && Group != uint32(EExportOrder::CreateSerialize)) continue;
				if (!Reader.ReadVarUInt(Counts[Group]) || Counts[Group] > Remaining) return false;
				// No current serializer declares a peer value read.
				if (Group != uint32(EExportOrder::CreateSerialize) && Counts[Group]) return false;
				Remaining -= Counts[Group];
			}
			for (uint32 Group = 0; Group < Counts.size(); ++Group)
			{
				for (uint64 I = 0; I < Counts[Group]; ++I)
				{
					FExportDependency Use{static_cast<EExportOrder>(Group)};
					int64 Raw = 0;
					if (!Reader.ReadVarInt(Raw) || !FPackageIndex::TryFromRaw(Raw, Use.Target) || Use.Target.IsNull()) return false;
					const uint32 Index = Use.Target.GetTableIndex();
					if (Use.Target.IsImport() ? Index >= Tables.Imports.size()
						: Index >= Tables.Exports.size() || (Cooked && Index == Source)) return false;
					if (!Cooked && !ReadRoute(Reader, Tables.Names, Use)) return false;
					if (!Out.empty() && Use <= Out.back()) return false;
					Out.push_back(std::move(Use));
				}
			}
			return Reader.IsAtEnd();
		}

		auto DecodeRanges(FByteView Bytes, FPackageDirectory& Directory, const std::vector<uint32>& Starts) -> bool
		{
			const auto& Summary = Directory.Tables.Metadata.Summary;
			const uint32 End = Summary.ThumbnailTableOffset ? Summary.ThumbnailTableOffset : Summary.FileSize;
			uint64 Remaining = DastMaximumTableEntries;
			auto& Ranges = Directory.Ranges;
			for (uint32 I = 0; I < Ranges.size(); ++I)
			{
				auto& Range = Ranges[I];
				const uint32 Next = I + 1 < Ranges.size() ? Ranges[I + 1].Offset : End - Summary.ValuesOffset;
				const uint32 Stop = I + 1 < Starts.size() ? Starts[I + 1] : static_cast<uint32>(Bytes.size());
				if ((!I && (Range.Offset || Starts[I])) || Next > End - Summary.ValuesOffset || Range.Offset >= Next
					|| !Range.ReflectedBytes || Range.ReflectedBytes >= Next - Range.Offset
					|| Starts[I] >= Stop || Stop > Bytes.size()) return false;
				Range.Size = Next - Range.Offset;
				Range.Offset += Summary.ValuesOffset;
				if (!DecodeDependencies(Bytes.subspan(Starts[I], Stop - Starts[I]), Directory.Tables, I,
					Remaining, Range.Dependencies)) return false;
			}
			return true;
		}

		auto DecodeRegion(FByteView Bytes, bool Native, FValueReader& State, FLinkerTables& Linker,
			FPackageExport& Export,
			std::vector<std::pair<uint32, uint32>>& Reflected,
			FPackageReaderResult* Diagnostic) -> bool
		{
			FBinaryReader Reader(Bytes);
			size_t Next = 0;
			bool bDuplicate = false;
			uint64 PropertyCount = 0;
			if (!Reader.ReadVarUInt(PropertyCount) || PropertyCount > DastMaximumTableEntries - Reflected.size()) return false;
			if (State.Index) State.Index->PropertyCount += static_cast<uint32>(PropertyCount);
			std::pair<uint32, uint32> Previous{};
			for (uint64 PropertyIndex = 0; PropertyIndex < PropertyCount; ++PropertyIndex)
			{
				FPropertyTag Property;
				Property.bNative = Native;
				if (!ReadTag(Reader, Linker.Names, Previous, Property))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, "Values");
				uint8 Provenance = 0;
				if (!Reader.ReadU8(Provenance) || Provenance > uint8(EPropertyProvenance::Forced)) return false;
				// Both regions are sorted by name ids. Check overlap without retaining tags.
				if (!Native) Reflected.push_back(Previous);
				else
				{
					while (Next < Reflected.size() && Reflected[Next] < Previous) ++Next;
					if (Next < Reflected.size() && Reflected[Next] == Previous) bDuplicate = true;
				}
				Property.Provenance = static_cast<EPropertyProvenance>(Provenance);
				if (State.Dependencies) State.Dependencies->Path.Field(0, Property, Previous.first, Previous.second);
				const std::string Path = Export.ObjectName + "." + Property.DeclaringType + "." + Property.FieldName;
				if (!ReadField(Reader, State, Linker, Property, Previous, State.bMaterialize, 0, Diagnostic, Path,
					Export.bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced,
					Export.bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced))
					return Diagnostic && !Diagnostic->Succeeded() ? false
						: Fail(Diagnostic, EPackageReaderFailure::InvalidValue,
							EPackageReaderReason::PropertyValue, Path);
				if (State.bMaterialize) State.AddField(Export.Properties, std::move(Property));
			}
			if (!Reader.IsAtEnd()) return Fail(Diagnostic, EPackageReaderFailure::InvalidValue,
				EPackageReaderReason::ValueTrailing, "Values");
			return !bDuplicate;
		}

		auto DecodeExport(FByteView Data, uint32 ReflectedBytes, FValueReader& State,
			FLinkerTables& Tables, FPackageExport& Export, FPackageReaderResult* Diagnostic) -> bool
		{
			std::vector<std::pair<uint32, uint32>> Reflected;
			State.RegionOffset = 0;
			if (!DecodeRegion(Data.first(ReflectedBytes), false, State, Tables, Export, Reflected, Diagnostic)) return false;
			State.RegionOffset = ReflectedBytes;
			if (State.Index) State.Index->NativeOffset = ReflectedBytes;
			return DecodeRegion(Data.subspan(ReflectedBytes), true, State, Tables, Export, Reflected, Diagnostic);
		}

		auto DecodeValues(FByteView Bytes, FValueReader& State, FPackageDirectory& Directory,
			std::vector<FPackageLoadImage::FPayload>* Payloads, FPackageReaderResult* Diagnostic) -> bool
		{
			auto& Tables = Directory.Tables;
			if (Payloads) Payloads->reserve(Tables.Exports.size());
			for (uint32 I = 0; I < Tables.Exports.size(); ++I)
			{
				auto& Export = Tables.Exports[I];
				auto& Range = Directory.Ranges[I];
				const auto Data = Bytes.subspan(Range.Offset, Range.Size);
				if (Payloads) State.Index = &Payloads->emplace_back().Data;
				State.Dependencies->Begin(Tables.Metadata.Summary.bCooked, I, Range.Dependencies);
				if (!DecodeExport(Data, Range.ReflectedBytes, State, Tables, Export, Diagnostic)) return false;
				if (!State.Dependencies->Matches())
					return Fail(Diagnostic, EPackageReaderFailure::InvalidTable, EPackageReaderReason::Directory, Export.ObjectName);
				if (Payloads)
				{
					auto& Payload = Payloads->back();
					auto& Index = Payload.Data;
					Index.Bytes.assign(Data.begin(), Data.end());
					// These tables survive worker handoff. Release growth slack before charging the image.
					Index.Fields.shrink_to_fit();
					Index.Records.shrink_to_fit();
					if (State.Retained)
						*State.Retained += CapacityBytes(Index.Bytes) + CapacityBytes(Index.Fields)
							+ CapacityBytes(Index.Records);
					for (auto& Use : Range.Dependencies)
					{
						if (!Use.Target.IsImport()) continue;
						if (State.Retained) *State.Retained += CapacityBytes(Use.Route);
						Payload.Imports.push_back(std::move(Use));
					}
					if (State.Retained) *State.Retained += CapacityBytes(Payload.Imports);
				}
				if (State.Retained)
					*State.Retained += Export.ObjectName.capacity() + Export.ClassName.capacity() + CapacityBytes(Export.Properties);
			}
			return true;
		}

	}

	namespace
	{
		auto DecodeHeader(FByteView Bytes, uint64 PhysicalBytes, uint64 BulkBytes,
			const FPackagePath& PackagePath, FPackageMetadata& Metadata, std::vector<std::string>& Names,
			FPackageReaderResult* Diagnostic, uint64* Retained = nullptr) -> bool
		{
			auto& Summary = Metadata.Summary;
			if (auto Result = Summary.Read(Bytes, PhysicalBytes); !Result)
			{
				*Diagnostic = std::move(Result);
				return false;
			}
			if (Bytes.size() < Summary.ImportOffset)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidFormatHeader, EPackageReaderReason::DeclaredExtent);
			if (!Summary.VerifyHeader(Bytes.first(Summary.ImportOffset)))
				return Fail(Diagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "Header");
			if (Summary.BulkDataSize != BulkBytes)
				return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::RegistryBulk, "Summary.Bulk");
			return DecodeNames(Bytes.subspan(Summary.SerializedSize, Summary.AssetRegistryDataOffset - Summary.SerializedSize),
					Names, Diagnostic, Retained)
				&& DecodeRegistry(Bytes.subspan(Summary.AssetRegistryDataOffset, Summary.ImportOffset - Summary.AssetRegistryDataOffset),
					Names, PackagePath, Metadata, Diagnostic, Retained);
		}

		enum class EReadScope { Directory, MainImage };

		auto DecodeDirectory(EReadScope Scope, FByteView PackageBytes, uint64 PhysicalSize, uint64 PhysicalBulkBytes,
			const FPackagePath& PackagePath, FPackageDirectory& Directory, FPackageReaderResult* OutDiagnostic, uint64* Retained = nullptr) -> bool
		{
			auto& Linker = Directory.Tables;
			std::vector<uint32> Starts;
			auto& Registry = Linker.Metadata;
			if (!DecodeHeader(PackageBytes, PhysicalSize, PhysicalBulkBytes,
				PackagePath, Registry, Linker.Names, OutDiagnostic, Retained)) return false;
			const auto& Summary = Registry.Summary;
			if (PackageBytes.size() < Summary.ValuesOffset)
				return Fail(OutDiagnostic, EPackageReaderFailure::InvalidDirectory, EPackageReaderReason::DeclaredExtent, "Directory");
			// The saved hash covers the directory, every export and all thumbnails.
			// Prefix callers validate the directory independently even with a full buffer.
			if (Scope == EReadScope::MainImage)
			{
				if (!Summary.VerifySavedHash(PackageBytes))
					return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "SavedHash");
			}
			else if (!Summary.VerifyDirectory(PackageBytes))
				return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "Directory");
			if (!DecodeImports(PackageBytes.subspan(Summary.ImportOffset, Summary.ExportOffset - Summary.ImportOffset),
					Linker.Names, Linker.Imports, OutDiagnostic, Retained)
				|| !DecodeExports(PackageBytes.subspan(Summary.ExportOffset, Summary.DependencyOffset - Summary.ExportOffset),
					Summary.ExportCount, Linker.Names, Linker.Exports, Directory.Ranges, Starts, OutDiagnostic)
				|| !DecodeRanges(PackageBytes.subspan(Summary.DependencyOffset, Summary.ValuesOffset - Summary.DependencyOffset), Directory, Starts))
			{
				return OutDiagnostic && OutDiagnostic->Failure != EPackageReaderFailure::None ? false
					: Fail(OutDiagnostic, EPackageReaderFailure::InvalidTable,
						EPackageReaderReason::MalformedTable);
			}

			std::set<std::string_view> Classes;
			for (const auto& Export : Linker.Exports) Classes.insert(Export.ClassName);
			if (!std::ranges::equal(Classes, Registry.ExportClasses))
				return Fail(OutDiagnostic, EPackageReaderFailure::InvalidRegistry, EPackageReaderReason::RegistryIdentity, "Registry.ExportClasses");

			// DecodeRegistry already proved that the export indices are unique and in range.
			for (const auto& Asset : Registry.TopLevelAssets)
			{
				if (Retained)
				{
					*Retained += Asset.AssetClassName.capacity() + CapacityBytes(Asset.AssetBundleData.Bundles);
					for (const auto& Bundle : Asset.AssetBundleData.Bundles) *Retained += CapacityBytes(Bundle.BundleAssets);
					for (const auto& Pair : Asset.TagsAndValues) *Retained += sizeof(Pair) + Pair.second.capacity();
				}
				const auto& Export = Linker.Exports[Asset.Export.GetTableIndex()];
				if (!Export.Outer.IsNull() || Export.ObjectName != Asset.AssetPath.GetAssetName()
					|| Export.ClassName != Asset.AssetClassName)
					return Fail(OutDiagnostic, EPackageReaderFailure::InvalidTopology,
						EPackageReaderReason::TopLevelTopology, Asset.AssetPath.ToString());
			}
			const auto RootCount = std::ranges::count_if(Linker.Exports,
				[](const auto& Export) { return Export.Outer.IsNull(); });
			if (static_cast<size_t>(RootCount) != Registry.TopLevelAssets.size())
				return Fail(OutDiagnostic, EPackageReaderFailure::InvalidTopology,
					EPackageReaderReason::MissingTopLevelAsset, "Registry.TopLevelAssets");

			std::string PreviousExportPath;
			for (uint32 ExportIndex = 0; ExportIndex < Linker.Exports.size(); ++ExportIndex)
			{
				FPackageExport& Export = Linker.Exports[ExportIndex];
				std::string ExportPath;
				FPackageIndex Index;
				FPackageIndex::TryExport(ExportIndex, Index);
				if (const auto Result = Linker.TryResolvePath(Index, ExportPath); !Result) return Fail(OutDiagnostic,
					EPackageReaderFailure::InvalidTopology, EPackageReaderReason::ExportTopology, "Exports", ToString(Result.error()));
				if (ExportIndex != 0 && !BytewiseLess(PreviousExportPath, ExportPath))
					return Fail(OutDiagnostic, EPackageReaderFailure::NonCanonical, EPackageReaderReason::NonCanonicalBytes, "Exports");
				PreviousExportPath = ExportPath;
			}

			return true;
		}

		auto ReadPackageImpl(FByteView PackageBytes,
			FByteView BulkBytes, uint64 PhysicalBulkBytes,
			bool bExternalPayloadAvailable, EExternalBulkPolicy Policy, const FPackagePath& PackagePath,
			FLinkerTables* OutLinker, FPackageMetadata* OutMetadata, std::vector<FPackageBulkDataEntry>* OutBulkEntries,
			uint64* OutRetainedBytes, FPackageReaderResult* OutDiagnostic,
			std::vector<FPackageLoadImage::FPayload>* Payloads = nullptr) -> bool
		{
			if (OutDiagnostic) OutDiagnostic->Reset();
			if (PhysicalBulkBytes > DastMaximumBulkBytes)
				return Fail(OutDiagnostic, EPackageReaderFailure::LimitExceeded,
					EPackageReaderReason::BulkLimit);
			uint64 RetainedBytes = 0;
			auto* Retained = OutRetainedBytes ? &RetainedBytes : nullptr;
			FPackageDirectory Directory;
			if (!DecodeDirectory(EReadScope::MainImage, PackageBytes, PackageBytes.size(), PhysicalBulkBytes, PackagePath, Directory,
				OutDiagnostic, Retained)) return false;
			auto& Linker = Directory.Tables;
			const auto& Registry = Linker.Metadata;
			const auto& Summary = Registry.Summary;
			std::vector<FPackageBulkDataEntry> Entries;
			const bool bMaterialize = OutLinker && !Payloads;
			FDependencyCheck Dependencies;
			FValueReader State{BulkBytes, PhysicalBulkBytes, bExternalPayloadAvailable, Policy,
				OutBulkEntries ? &Entries : nullptr, bMaterialize, Retained, &Dependencies};
			if (!DecodeValues(PackageBytes, State, Directory, Payloads, OutDiagnostic)) return false;
			if (Retained && Payloads) *Retained += CapacityBytes(*Payloads);
			if (bExternalPayloadAvailable && !BulkBytes.empty()
				&& FXxHash128::HashBuffer(BulkBytes) != Registry.Summary.BulkDataHash)
				return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch,
					EPackageReaderReason::ExternalBulkHash, "Registry.Bulk");
			if (State.Offset != PhysicalBulkBytes)
				return Fail(OutDiagnostic, EPackageReaderFailure::InvalidBulkData,
					EPackageReaderReason::BulkCoverage, "Values");
			if (Summary.ThumbnailTableOffset)
			{
				const auto Images = PackageBytes.subspan(Summary.ThumbnailImagesOffset);
				const auto Table = PackageBytes.subspan(Summary.ThumbnailTableOffset,
					Summary.ThumbnailImagesOffset - Summary.ThumbnailTableOffset);
				if (!VisitThumbnails(Table, Images.size(),
					[&](const std::string& Name, uint32 Width, uint32 Height, uint64 Offset, uint64 Size, FXxHash128) {
#if DURIN_WITH_EDITORONLY_DATA
						if (!OutLinker) return true;
						const auto Bytes = Images.subspan(Offset, Size);
						const auto Item = Linker.Thumbnails.emplace(Name,
							FObjectThumbnail{Width, Height, FByteBuffer(Bytes.begin(), Bytes.end())}).first;
						if (Retained)
							*Retained += sizeof(*Item) + Item->first.capacity() + Item->second.CompressedImageData.capacity();
#endif
						return true;
					}))
					return Fail(OutDiagnostic, EPackageReaderFailure::InvalidDirectory, EPackageReaderReason::Directory, "Thumbnails");
			}
			if (OutRetainedBytes)
				*OutRetainedBytes = RetainedBytes + sizeof(Linker) + CapacityBytes(Linker.Names) + CapacityBytes(Linker.Imports)
					+ CapacityBytes(Linker.Exports) + CapacityBytes(Registry.TopLevelAssets) + CapacityBytes(Registry.CustomVersions)
					+ CapacityBytes(Registry.HardPackageDependencies) + CapacityBytes(Registry.SoftPackageDependencies)
					+ CapacityBytes(Registry.BuildPackageDependencies) + CapacityBytes(Registry.ExportClasses)
					+ CapacityBytes(Registry.SearchableNames);
			if (OutLinker) *OutLinker = std::move(Linker);
			if (OutMetadata) *OutMetadata = std::move(Linker.Metadata);
			if (OutBulkEntries) *OutBulkEntries = std::move(Entries);
			return true;
		}
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto LoadThumbnailsFromPackage(const std::filesystem::path& Filename, std::span<const std::string> ObjectNames,
		FThumbnailMap& Out, uint64 MaximumThumbnailBytes) -> FPackageReaderResult
	{
		auto Lease = FPackageFileAccess::TryReadPackage(Filename);
		if (!Lease) return {EPackageReaderFailure::InvalidFormatHeader, Filename.string(), EPackageReaderReason::InputExtent, "Package is being written."};
		auto File = IPlatformFile::GetPlatformPhysical().OpenRead(Filename, IPlatformFile::EOpenReadFlags::None);
		if (!File) return {EPackageReaderFailure::InvalidFormatHeader, Filename.string(), EPackageReaderReason::InputExtent, File.error().GetMessage()};
		auto& Handle = **File;
		const int64 FileSize = Handle.Size();
		auto Read = [&](uint64 Offset, FByteBuffer& Bytes) {
			return Bytes.empty() || (Handle.Seek(Offset) && Handle.Read(reinterpret_cast<uint8*>(Bytes.data()), Bytes.size()));
		};
		FPackageFileSummary Summary;
		FByteBuffer Header(Summary.SerializedSize);
		if (FileSize < 0 || !Read(0, Header))
			return {EPackageReaderFailure::InvalidFormatHeader, Filename.string(), EPackageReaderReason::InputExtent};
		if (auto Result = Summary.Read(Header, FileSize); !Result) return Result;
		Header.resize(Summary.ImportOffset);
		if (!Handle.Read(reinterpret_cast<uint8*>(Header.data() + Summary.SerializedSize), Header.size() - Summary.SerializedSize)
			|| !Summary.VerifyHeader(Header))
			return {EPackageReaderFailure::HashMismatch, "Header", EPackageReaderReason::DigestMismatch};
		FThumbnailMap Found;
		FPackageReaderResult Error;
		if (Summary.ThumbnailTableOffset)
		{
			const uint32 TableSize = Summary.ThumbnailImagesOffset - Summary.ThumbnailTableOffset;
			if (TableSize > MaximumThumbnailBytes)
				return {EPackageReaderFailure::LimitExceeded, "ThumbnailDirectory", EPackageReaderReason::Directory};
			uint64 Remaining = MaximumThumbnailBytes - TableSize;
			FByteBuffer Directory(TableSize);
			if (!Read(Summary.ThumbnailTableOffset, Directory) || !Summary.VerifyThumbnailTable(Directory))
				return {EPackageReaderFailure::HashMismatch, "ThumbnailDirectory", EPackageReaderReason::DigestMismatch};
			std::unordered_set<std::string_view> Requested(ObjectNames.begin(), ObjectNames.end());
			if (!VisitThumbnails(Directory, Summary.FileSize - Summary.ThumbnailImagesOffset,
				[&](const std::string& Name, uint32 Width, uint32 Height, uint64 Offset, uint64 Size, FXxHash128 Hash) {
					if (!Requested.contains(Name)) return true;
					if (Size > Remaining)
					{
						Error = {EPackageReaderFailure::LimitExceeded, Name, EPackageReaderReason::Directory};
						return false;
					}
					Remaining -= Size;
					FByteBuffer Bytes(Size);
					if (!Read(Summary.ThumbnailImagesOffset + Offset, Bytes) || FXxHash128::HashBuffer(Bytes) != Hash)
					{
						Error = {EPackageReaderFailure::HashMismatch, Name, EPackageReaderReason::DigestMismatch};
						return false;
					}
					Found.emplace(Name, FObjectThumbnail{Width, Height, std::move(Bytes)});
					return true;
				}))
				return Error.Succeeded() ? FPackageReaderResult{EPackageReaderFailure::InvalidDirectory, "Thumbnails", EPackageReaderReason::Directory} : Error;
		}
		Out = std::move(Found);
		return {};
	}
#endif

	auto ReadPackageDirectory(FByteView Prefix, uint64 PhysicalSize, uint64 BulkSize,
		const FPackagePath& Path, FPackageDirectory& Out) -> FPackageReaderResult
	{
		FPackageDirectory Directory;
		FPackageReaderResult Result;
		if (DecodeDirectory(EReadScope::Directory, Prefix, PhysicalSize, BulkSize, Path, Directory, &Result))
			Out = std::move(Directory);
		else if (Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, "Directory", EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto ReadPackageRegistry(FByteView FrontMatter,
		uint64 PhysicalPackageBytes, uint64 PhysicalBulkBytes,
		const FPackagePath& PackagePath, FPackageMetadata& OutRegistry) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		std::vector<std::string> Names;
		FPackageMetadata Metadata;
		if (DecodeHeader(FrontMatter, PhysicalPackageBytes, PhysicalBulkBytes, PackagePath, Metadata, Names, &Result))
			OutRegistry = std::move(Metadata);
		else if (Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto FPackageLoadImage::Read(FByteView Main, uint64 BulkSize, const FPackagePath& Path,
		std::vector<FPackageBulkDataEntry>* Entries, uint64* Retained) -> FPackageReaderResult
	{
		std::vector<FPayload> Pending;
		FPackageReaderResult Result;
		if (ReadPackageImpl(Main, {}, BulkSize, false, EExternalBulkPolicy::ValidateOnly,
			Path, &Tables, nullptr, Entries, Retained, &Result, &Pending))
			Payloads = std::move(Pending);
		else if (Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto FExportData::Read(const FLinkerTables& Tables, FPropertyTypeName Type, uint32& Next,
		FSerializedValue& Leaf, uint32& Count, FByteView* Payload) const -> bool
	{
		if (Next >= Bytes.size() || Type.IsEmpty()) return false;
		FBinaryReader Reader(FByteView(Bytes).subspan(Next));
		const auto Kind = Type.GetKind();
		if (Kind == EValueKind::Struct)
		{
			uint8 Baseline;
			uint64 Size;
			if (!Reader.ReadU8(Baseline) || !Reader.ReadVarUInt(Size)) return false;
			Leaf.Baseline = static_cast<EArchiveStructBaseline>(Baseline);
			if (Size)
			{
				const auto It = std::ranges::lower_bound(Records, Next, {}, &FRecord::Offset);
				if (It == Records.end() || It->Offset != Next || It->Count != Size) return false;
				Next = It->End;
				return true;
			}
		}
		else if (Kind == EValueKind::Array || Kind == EValueKind::FixedArray || Kind == EValueKind::Map)
		{
			uint64 Size;
			if (!Reader.ReadVarUInt(Size) || Size > DastMaximumContainerElements) return false;
			Count = static_cast<uint32>(Size);
		}
		else
		{
			// Leaf scratch is reused across siblings. Reset only non-overwritten data.
			if (Kind == EValueKind::Intrinsic) Leaf.ComponentBits.clear();
			if (Kind == EValueKind::SoftReference) Leaf.Text.clear();
			if (Kind == EValueKind::BulkData) Leaf = {};
			FValueReader State{{}, Tables.Metadata.Summary.BulkDataSize, false, EExternalBulkPolicy::ValidateOnly,
				nullptr, false, nullptr, nullptr};
			State.bValidated = true;
			State.InlinePayload = Payload;
			if (!ReadValue(Reader, State, Tables, Type, Leaf, true, 0, nullptr, {})) return false;
		}
		Next += static_cast<uint32>(Reader.Tell());
		return true;
	}

	auto ValidatePackage(FByteView PackageBytes, FByteView BulkBytes, const FPackagePath& PackagePath,
		FPackageMetadata& OutMetadata) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		if (!ReadPackageImpl(PackageBytes, BulkBytes, BulkBytes.size(), true, EExternalBulkPolicy::ValidateOnly,
			PackagePath, nullptr, &OutMetadata, nullptr, nullptr, &Result) && Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto ReadPackage(FByteView PackageBytes,
		FByteView BulkBytes, const FPackagePath& PackagePath,
		FLinkerTables& OutLinker, EExternalBulkPolicy Policy,
		std::vector<FPackageBulkDataEntry>* OutBulkEntries) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		if (!ReadPackageImpl(PackageBytes, BulkBytes, BulkBytes.size(), true, Policy,
			PackagePath, &OutLinker, nullptr, OutBulkEntries, nullptr, &Result) && Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto ReadPackageMetadata(FByteView PackageBytes,
		uint64 PhysicalBulkBytes, const FPackagePath& PackagePath,
		FLinkerTables& OutLinker, std::vector<FPackageBulkDataEntry>* OutBulkEntries,
		uint64* OutRetainedBytes) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		if (!ReadPackageImpl(PackageBytes, {}, PhysicalBulkBytes, false, EExternalBulkPolicy::ValidateOnly,
			PackagePath, &OutLinker, nullptr, OutBulkEntries, OutRetainedBytes, &Result) && Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

}
