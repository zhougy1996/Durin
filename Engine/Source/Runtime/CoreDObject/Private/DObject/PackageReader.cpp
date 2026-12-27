#include "DObject/AssetManagementSerialization.h"
#include "DObject/PackageContainer.h"
#include "PackageFormatInternal.h"
#include "DObject/PackageFormat.h"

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

		struct FValueReader
		{
			FByteView Bytes;
			uint64 Size;
			bool bAvailable;
			EExternalBulkPolicy Policy;
			uint64 Offset = 0;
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
			std::vector<std::string>& Out, FPackageReaderResult* Diagnostic) -> bool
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
			}
			if (!Reader.IsAtEnd()) return Fail(Diagnostic, EPackageReaderFailure::InvalidTable,
				EPackageReaderReason::NameTableTrailing, "Names");
			Out = std::move(Names);
			return true;
		}

		auto DecodeImports(FByteView Bytes, const std::vector<std::string>& Names, std::vector<FPackageImport>& Out,
			FPackageReaderResult* Diagnostic) -> bool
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
			FPackageReaderResult* Diagnostic) -> bool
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
					if (ListIndex == 4) Registry.ExportClasses.push_back(Names[Id - 1]);
					else if (ListIndex == 2) Registry.SearchableNames.push_back(Names[Id - 1]);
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
				Exports.push_back({.ObjectName = Names[ObjectId - 1], .ClassName = Names[ClassId - 1],
					.Outer = OuterIndex, .ObjectFlags = static_cast<EObjectFlags>(Flags) & PackageLoadFlags});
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

		auto ReadTag(FBinaryReader& Reader, const std::vector<std::string>& Names, std::pair<uint64, uint64>& Previous, FPropertyTag& Tag) -> bool
		{
			uint32 Owner = 0, Name = 0;
			if (!ReadNameId(Reader, Names, Owner) || !ReadNameId(Reader, Names, Name)
				|| std::pair<uint64, uint64>{Owner, Name} <= Previous) return false;
			Previous = {Owner, Name};
			uint64 Remaining = DastMaximumTableEntries;
			Tag.Type = ReadTaggedType(Reader, Names, Remaining);
			if (Tag.Type.IsEmpty()) return false;
			Tag.DeclaringType = Names[Owner - 1];
			Tag.FieldName = Names[Name - 1];
			return true;
		}

		auto ReadValue(FBinaryReader& Reader, FValueReader& State, const FLinkerTables& Linker, FPropertyTypeName Type, FSerializedValue& Value, uint32 Depth,
			FPackageReaderResult* Diagnostic, const std::string& Path,
			bool bAllowBaseline = false, bool bAllowTypeDefault = false) -> bool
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
					Value.ComponentBits.push_back(Bits);
				}
				break;
			}
			case EValueKind::Struct:
			{
				uint64 Count = 0;
				uint8 Baseline = 0;
				if (!Reader.ReadU8(Baseline) || Baseline > 2)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::StructBaseline, Path);
				Value.Baseline = static_cast<EArchiveStructBaseline>(Baseline);
				if ((Value.Baseline == EArchiveStructBaseline::Parent && !bAllowBaseline)
					|| (Value.Baseline == EArchiveStructBaseline::TypeDefault && !bAllowTypeDefault))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::StructBaseline, Path);
				if (!Reader.ReadVarUInt(Count) || Count > DastMaximumTableEntries) return false;
				std::pair<uint64, uint64> Previous{};
				for (uint64 Index = 0; Index < Count; ++Index)
				{
					FPropertyTag Tag;
					if (!ReadTag(Reader, Names, Previous, Tag) || Tag.DeclaringType != Type.GetQualifiedName())
						return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
					uint8 Provenance = 0;
					if (!Reader.ReadU8(Provenance) || Provenance > uint8(EPropertyProvenance::Forced))
						return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, Path);
					Tag.Provenance = static_cast<EPropertyProvenance>(Provenance);
					const bool bInherited = Value.Baseline != EArchiveStructBaseline::Complete && Provenance != uint8(EPropertyProvenance::Forced);
					if (!ReadValue(Reader, State, Linker, Tag.Type, Tag.Value, Depth + 1,
						Diagnostic, Path + "." + Tag.FieldName, bInherited, bAllowTypeDefault && bInherited)) return false;
					Value.Properties.push_back(std::move(Tag));
				}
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
					Value.Bytes.resize(Count * Layout.GetStride());
				}
				FCanonicalMapKeyWriter PreviousKey, Key;
				FSerializedValue Scalar;
				for (size_t Index = 0; Index < Count; ++Index)
				{
					for (size_t Side = 0; Side < Types.size(); ++Side)
					{
						auto& Child = Layout.IsPacked() ? Scalar : Value.Elements.emplace_back();
						if (Layout.IsPacked())
						{
							if (!ReadValue(Reader, State, Linker, Types[Side], Child, Depth + 1, Diagnostic, Path))
							{
								if (Diagnostic) Diagnostic->LogicalPath = Path + "[" + std::to_string(Index) + "]";
								return false;
							}
							Layout.StoreScalar(Value.Bytes, Index, Side, Child);
						}
						else if (!ReadValue(Reader, State, Linker, Types[Side], Child, Depth + 1, Diagnostic,
							Path + "[" + std::to_string(Index) + "]", false, bAllowTypeDefault && (!Map || Side == 1))) return false;
						if (Map && Side == 0)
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
			{ int64 Raw = 0; if (!Reader.ReadVarInt(Raw) || !FPackageIndex::TryFromRaw(Raw, Value.Reference)) return false;
				if ((Value.Reference.IsExport() && Value.Reference.GetTableIndex() >= Linker.Exports.size())
					|| (Value.Reference.IsImport() && Value.Reference.GetTableIndex() >= Linker.Imports.size()))
					return Fail(Diagnostic, EPackageReaderFailure::InvalidIndex, EPackageReaderReason::PropertyValue, Path); break; }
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
				Value.Bytes.assign(Bytes.begin(), Bytes.end()); break;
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
						|| Value.BulkOffset != ((State.Offset + Mask) & ~Mask)
						|| Value.BulkOffset > State.Size || Size > State.Size - Value.BulkOffset)
						return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkRange, Path);
					const uint64 Previous = State.Offset;
					State.Offset = Value.BulkOffset + Size;
					if (State.Policy == EExternalBulkPolicy::ValidateOnly)
					{
						Value.BulkStoredSize = Size;
						Value.bBulkPayloadAvailable = false;
					}
					if (!State.bAvailable) break;
					if (!std::ranges::all_of(State.Bytes.subspan(Previous, Value.BulkOffset - Previous),
						[](std::byte Byte) { return Byte == std::byte{0}; }))
						return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkRange, Path);
					Payload = State.Bytes.subspan(Value.BulkOffset, Size);
				}
				else return Fail(Diagnostic, EPackageReaderFailure::InvalidBulkData, EPackageReaderReason::BulkDescriptor, Path);
				if (FXxHash128::HashBuffer(Payload) != Hash)
					return Fail(Diagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::BulkHash, Path);
				if (Value.bBulkPayloadAvailable) Value.Bytes.assign(Payload.begin(), Payload.end());
				break;
			}
			}
			return true;
		}

		auto DecodeValues(FByteView Bytes, FValueReader& State, FLinkerTables& Linker,
			FPackageReaderResult* Diagnostic) -> bool
		{
			auto& Exports = Linker.Exports;
			FBinaryReader Reader(Bytes);
			for (uint64 ExportIndex = 0; ExportIndex < Exports.size(); ++ExportIndex)
			{
				uint64 ExportId = 0, PropertyCount = 0;
				if (!Reader.ReadVarUInt(ExportId) || ExportId != ExportIndex + 1) return false;
				uint8 Baseline = 0;
				if (!Reader.ReadU8(Baseline) || Baseline > 1)
					return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ExportBaseline, "Values");
				Exports[ExportIndex].bUseClassDefaults = Baseline != 0;
				if (!Reader.ReadVarUInt(PropertyCount) || PropertyCount > DastMaximumTableEntries) return false;
				std::pair<uint64, uint64> Previous{};
				for (uint64 PropertyIndex = 0; PropertyIndex < PropertyCount; ++PropertyIndex)
				{
					FPropertyTag Property;
					if (!ReadTag(Reader, Linker.Names, Previous, Property))
						return Fail(Diagnostic, EPackageReaderFailure::InvalidValue, EPackageReaderReason::ValueShape, "Values");
					uint8 Provenance = 0;
					if (!Reader.ReadU8(Provenance) || Provenance > uint8(EPropertyProvenance::Forced)) return false;
					Property.Provenance = static_cast<EPropertyProvenance>(Provenance);
					const std::string Path = Exports[ExportIndex].ObjectName + "." + Property.DeclaringType + "." + Property.FieldName;
					if (!ReadValue(Reader, State, Linker, Property.Type, Property.Value, 0, Diagnostic, Path,
						Exports[ExportIndex].bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced,
						Exports[ExportIndex].bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced))
						return Diagnostic && !Diagnostic->Succeeded() ? false
							: Fail(Diagnostic, EPackageReaderFailure::InvalidValue,
								EPackageReaderReason::PropertyValue, Path);
					Exports[ExportIndex].Properties.push_back(std::move(Property));
				}
			}
			return Reader.IsAtEnd() || Fail(Diagnostic, EPackageReaderFailure::InvalidValue,
				EPackageReaderReason::ValueTrailing, "Values");
		}

	}

	namespace
	{
		auto DecodeHeader(FByteView Bytes, uint64 PhysicalBytes, uint64 BulkBytes,
			const FPackagePath& PackagePath, FPackageMetadata& Metadata, std::vector<std::string>& Names,
			FPackageReaderResult* Diagnostic) -> bool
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
					Names, Diagnostic)
				&& DecodeRegistry(Bytes.subspan(Summary.AssetRegistryDataOffset, Summary.ImportOffset - Summary.AssetRegistryDataOffset),
					Names, PackagePath, Metadata, Diagnostic);
		}

		auto ReadPackageImpl(FByteView PackageBytes,
			FByteView BulkBytes, uint64 PhysicalBulkBytes,
			bool bExternalPayloadAvailable, EExternalBulkPolicy Policy, const FPackagePath& PackagePath,
			FLinkerTables& OutLinker, FPackageReaderResult* OutDiagnostic) -> bool
		{
			if (OutDiagnostic) OutDiagnostic->Reset();
			if (PhysicalBulkBytes > DastMaximumBulkBytes)
				return Fail(OutDiagnostic, EPackageReaderFailure::LimitExceeded,
					EPackageReaderReason::BulkLimit);
			FLinkerTables Linker;
			auto& Registry = Linker.Metadata;
			if (!DecodeHeader(PackageBytes, PackageBytes.size(), PhysicalBulkBytes,
				PackagePath, Registry, Linker.Names, OutDiagnostic)) return false;
			const auto& Summary = Registry.Summary;
			if (!Summary.VerifyPayload(PackageBytes))
				return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "Payload");
			FValueReader State{BulkBytes, PhysicalBulkBytes, bExternalPayloadAvailable, Policy};
			const uint32 End = Summary.ThumbnailTableOffset ? Summary.ThumbnailTableOffset : Summary.FileSize;
			if (!DecodeImports(PackageBytes.subspan(Summary.ImportOffset, Summary.ExportOffset - Summary.ImportOffset),
					Linker.Names, Linker.Imports, OutDiagnostic)
				|| !DecodeExports(PackageBytes.subspan(Summary.ExportOffset, Summary.ValuesOffset - Summary.ExportOffset),
					Summary.ExportCount, Linker.Names, Linker.Exports, OutDiagnostic)
				|| !DecodeValues(PackageBytes.subspan(Summary.ValuesOffset, End - Summary.ValuesOffset), State, Linker, OutDiagnostic))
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

			if (bExternalPayloadAvailable && !BulkBytes.empty()
				&& FXxHash128::HashBuffer(BulkBytes) != Registry.Summary.BulkDataHash)
				return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch,
					EPackageReaderReason::ExternalBulkHash, "Registry.Bulk");
			if (State.Offset != PhysicalBulkBytes)
				return Fail(OutDiagnostic, EPackageReaderFailure::InvalidBulkData,
					EPackageReaderReason::BulkCoverage, "Values");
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

			if (Summary.ThumbnailTableOffset)
			{
				const auto Images = PackageBytes.subspan(Summary.ThumbnailImagesOffset);
				const auto Table = PackageBytes.subspan(Summary.ThumbnailTableOffset,
					Summary.ThumbnailImagesOffset - Summary.ThumbnailTableOffset);
				if (!Summary.VerifyThumbnailTable(Table))
					return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "ThumbnailTable");
				if (!VisitThumbnails(Table, Images.size(),
					[&](const std::string& Name, uint32 Width, uint32 Height, uint64 Offset, uint64 Size, FXxHash128 Hash) {
						auto Bytes = Images.subspan(Offset, Size);
						if (FXxHash128::HashBuffer(Bytes) != Hash) return false;
#if DURIN_WITH_EDITORONLY_DATA
						Linker.Thumbnails.emplace(Name, FObjectThumbnail{Width, Height, FByteBuffer(Bytes.begin(), Bytes.end())});
#endif
						return true;
					}))
					return Fail(OutDiagnostic, EPackageReaderFailure::InvalidDirectory, EPackageReaderReason::Directory, "Thumbnails");
			}
			if (!Summary.VerifySavedHash(PackageBytes))
				return Fail(OutDiagnostic, EPackageReaderFailure::HashMismatch, EPackageReaderReason::DigestMismatch, "SavedHash");
			OutLinker = std::move(Linker);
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

	auto ReadPackage(FByteView PackageBytes,
		FByteView BulkBytes, const FPackagePath& PackagePath,
		FLinkerTables& OutLinker, EExternalBulkPolicy Policy) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		if (!ReadPackageImpl(PackageBytes, BulkBytes, BulkBytes.size(), true, Policy,
			PackagePath, OutLinker, &Result) && Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

	auto ReadPackageMetadata(FByteView PackageBytes,
		uint64 PhysicalBulkBytes, const FPackagePath& PackagePath,
		FLinkerTables& OutLinker) -> FPackageReaderResult
	{
		FPackageReaderResult Result;
		if (!ReadPackageImpl(PackageBytes, {}, PhysicalBulkBytes, false, EExternalBulkPolicy::ValidateOnly,
			PackagePath, OutLinker, &Result) && Result.Succeeded())
			Result = {EPackageReaderFailure::InvalidTable, {}, EPackageReaderReason::MalformedTable};
		return Result;
	}

}
