#include "DObject/AssetManagementSerialization.h"
#include "PackageDiagnosticInternal.h"
#include "PackageFormatInternal.h"
#include "DObject/PackageFormat.h"

#include "DObject/CanonicalMapKey.h"
#include "Serialization/BinaryEnvelope.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::ObjectPackage
{
	using namespace Private;
	namespace
	{
		constexpr uint64 PreambleBytes = BinaryEnvelopePreambleBytes;
		constexpr uint64 FormatHeaderOffset = DastFormatHeaderOffset;
		constexpr uint64 DirectoryOffset = DastDirectoryOffset;
		constexpr uint64 FirstSectionOffset = DirectoryOffset
			+ uint64(DastSectionCount) * DastSectionEntryBytes;

		static_assert(PreambleBytes == 64);
		static_assert(FormatHeaderOffset == 64);
		static_assert(DirectoryOffset == 96);
		static_assert(FirstSectionOffset == 528);
		static_assert(FirstSectionOffset == DastFirstSectionOffset);

		struct FBulkOccurrence
		{
			const FSerializedValue* Value = nullptr;
			uint32 ExportId = 0;
			uint32 SchemaId = 0;
			uint32 FieldId = 0;
			std::string LogicalPath;
		};

		struct FFrozenPackage
		{
			const FLinkerTables* Source = nullptr;
			std::vector<std::string> Names;
			std::vector<FSerializedType> Types;
			std::vector<FSerializedSchema> Schemas;
			std::vector<FCustomVersion> CustomVersions;
			std::vector<uint32> ImportOrder;
			std::vector<uint32> ExportOrder;
			std::vector<uint32> ImportRemap;
			std::vector<uint32> ExportRemap;
			std::vector<std::string> ExportPaths;
			std::vector<FBulkOccurrence> BulkValues;
		};

		struct FSection
		{
			EDastSection Kind{};
			FByteBuffer Bytes;
			uint64 Offset = 0;
			FXxHash128 Hash;
		};

		auto Fail(FPackageWriterResult* Diagnostic, EPackageWriterFailure Failure,
			EPackageWriterReason Reason, std::string Path = {},
			std::string Message = {}, std::string Subject = {}) -> bool
		{
			if (Diagnostic) *Diagnostic = {Failure, std::move(Path), Reason, std::move(Message), std::move(Subject)};
			return false;
		}

		auto CompareIdentity(std::initializer_list<std::pair<std::string_view, std::string_view>> Parts) -> int
		{
			for (const auto& [Left, Right] : Parts)
			{
				if (BytewiseLess(Left, Right)) return -1;
				if (BytewiseLess(Right, Left)) return 1;
			}
			return 0;
		}

		auto AddName(std::vector<std::string>& Names, std::string_view Name,
			FPackageWriterResult* Diagnostic, std::string_view Path, bool bNullable = false) -> bool
		{
			if (Name.empty())
				return bNullable || Fail(Diagnostic, EPackageWriterFailure::InvalidInput,
					EPackageWriterReason::RequiredNameEmpty, std::string(Path));
			if (Name.size() > DastMaximumStringBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::NameLimit, std::string(Path));
			if (!IsValidUtf8(Name))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidUtf8,
					EPackageWriterReason::InvalidNameUtf8, std::string(Path));
			Names.emplace_back(Name);
			return true;
		}

		auto FindNameId(const FFrozenPackage& Frozen, std::string_view Name) -> uint32
		{
			if (Name.empty()) return 0;
			const auto It = std::lower_bound(Frozen.Names.begin(), Frozen.Names.end(), Name,
				[](const std::string& Left, std::string_view Right) { return BytewiseLess(Left, Right); });
			return It == Frozen.Names.end() || *It != Name ? 0
				: static_cast<uint32>(std::distance(Frozen.Names.begin(), It) + 1);
		}

		auto FindTypeId(const FFrozenPackage& Frozen, const FSerializedType& Type) -> uint32
		{
			const auto It = std::lower_bound(Frozen.Types.begin(), Frozen.Types.end(), Type);
			return It == Frozen.Types.end() || *It != Type ? 0
				: static_cast<uint32>(std::distance(Frozen.Types.begin(), It) + 1);
		}

		auto FindSchemaId(const FFrozenPackage& Frozen, std::string_view Name) -> uint32
		{
			const auto It = std::lower_bound(Frozen.Schemas.begin(), Frozen.Schemas.end(), Name,
				[](const FSerializedSchema& Left, std::string_view Right)
				{ return BytewiseLess(Left.QualifiedName, Right); });
			return It == Frozen.Schemas.end() || It->QualifiedName != Name ? 0
				: static_cast<uint32>(std::distance(Frozen.Schemas.begin(), It) + 1);
		}

		auto FindFieldId(const FSerializedSchema& Schema, std::string_view Name) -> uint32
		{
			const auto It = std::ranges::lower_bound(Schema.Fields, Name, BytewiseLess, &FSerializedField::Name);
			return It == Schema.Fields.end() || It->Name != Name ? 0
				: static_cast<uint32>(It - Schema.Fields.begin() + 1);
		}

		auto ValidateType(const FSerializedType& Type, uint32 Depth,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			if (Depth > DastMaximumValueDepth)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::TypeDepth, std::string(Path));
			if (!IsValidTypeShape(Type.Kind, Type.QualifiedName, Type.Parameter, Type.Children.size()))
			{
				auto Reason = EPackageWriterReason::ScalarChildren;
				switch (Type.Kind)
				{
				case EValueKind::Enum: Reason = EPackageWriterReason::InvalidEnumType; break;
				case EValueKind::Intrinsic: Reason = EPackageWriterReason::InvalidIntrinsicType; break;
				case EValueKind::Struct: Reason = EPackageWriterReason::MissingStructName; break;
				case EValueKind::FixedArray: Reason = EPackageWriterReason::InvalidFixedArrayType; break;
				case EValueKind::Array: Reason = EPackageWriterReason::InvalidArrayType; break;
				case EValueKind::Map: Reason = EPackageWriterReason::InvalidMapType; break;
				default: break;
				}
				return Fail(Diagnostic, EPackageWriterFailure::InvalidType, Reason, std::string(Path));
			}
			for (const FSerializedType& Child : Type.Children)
				if (!ValidateType(Child, Depth + 1, Diagnostic, Path)) return false;
			return true;
		}

		auto CollectType(const FSerializedType& Type, std::vector<FSerializedType>& Types,
			std::vector<std::string>& Names, FPackageWriterResult* Diagnostic,
			std::string_view Path) -> bool
		{
			if (!ValidateType(Type, 0, Diagnostic, Path)) return false;
			if (!Type.QualifiedName.empty() && !AddName(Names, Type.QualifiedName, Diagnostic, Path)) return false;
			for (const FSerializedType& Child : Type.Children)
				if (!CollectType(Child, Types, Names, Diagnostic, Path)) return false;
			Types.push_back(Type);
			return true;
		}

		auto ResolveExportPaths(const FLinkerTables& Linker,
			std::vector<std::string>& Out, FPackageWriterResult* Diagnostic) -> bool
		{
			Out.resize(Linker.Exports.size());
			for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
			{
				FPackageIndex PackageIndex;
				if (!FPackageIndex::TryExport(Index, PackageIndex))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::UnresolvedTablePath, "Exports[" + std::to_string(Index) + "]");
				const auto Result = Linker.TryResolvePath(PackageIndex, Out[Index]);
				if (!Result || Out[Index].empty())
					return Fail(Diagnostic,
						!Result && Result.error().Code == ELinkerError::OuterCycle
							? EPackageWriterFailure::InvalidTopology : EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::UnresolvedTablePath,
						"Exports[" + std::to_string(Index) + "]", Result ? std::string{} : ToString(Result.error()));
			}
			return true;
		}

		auto RemapIndex(const FFrozenPackage& Frozen, FPackageIndex Index, int64& Out,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			if (Index.IsNull()) { Out = 0; return true; }
			if (Index.IsImport())
			{
				if (Index.GetTableIndex() >= Frozen.ImportRemap.size())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::ImportIndex, std::string(Path));
				Out = -int64(Frozen.ImportRemap[Index.GetTableIndex()] + 1);
				return true;
			}
			if (Index.GetTableIndex() >= Frozen.ExportRemap.size())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
					EPackageWriterReason::ExportIndex, std::string(Path));
			Out = int64(Frozen.ExportRemap[Index.GetTableIndex()] + 1);
			return true;
		}

		auto CollectValue(FFrozenPackage& Frozen, const FSerializedType& Type,
			const FSerializedValue& Value, uint32 ExportId, uint32 SchemaId, uint32 FieldId,
			std::string Path, uint32 Depth, FPackageWriterResult* Diagnostic,
			bool bAllowBaseline = false, bool bAllowTypeDefault = false, bool bTypeRelative = false) -> bool
		{
			if (uint8(Value.Baseline) > uint8(EArchiveStructBaseline::TypeDefault)
				|| (Value.Baseline != EArchiveStructBaseline::Complete && Type.Kind != EValueKind::Struct)
				|| (Value.Baseline == EArchiveStructBaseline::Parent && !bAllowBaseline)
				|| (Value.Baseline == EArchiveStructBaseline::TypeDefault && !bAllowTypeDefault))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
					EPackageWriterReason::InvalidStructBaseline, Path);
			if (Depth > DastMaximumValueDepth)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::ValueDepth, std::move(Path));
			bTypeRelative = Value.Baseline == EArchiveStructBaseline::TypeDefault
				|| (bTypeRelative && Value.Baseline == EArchiveStructBaseline::Parent);
			switch (Type.Kind)
			{
			case EValueKind::I8: case EValueKind::I16: case EValueKind::I32: case EValueKind::I64:
				if (!SignedFits(Type.Kind, Value.Signed))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::SignedRange, Path);
				break;
			case EValueKind::U8: case EValueKind::U16: case EValueKind::U32: case EValueKind::U64:
				if (!UnsignedFits(Type.Kind, Value.Unsigned))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::UnsignedRange, Path);
				break;
			case EValueKind::F32:
				if (Value.FloatingBits > std::numeric_limits<uint32>::max())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::Float32Width, Path);
				break;
			case EValueKind::Enum:
			{
				const EValueKind Storage = static_cast<EValueKind>(Type.Parameter);
				if ((Storage >= EValueKind::I8 && Storage <= EValueKind::I64 && !SignedFits(Storage, Value.Signed))
					|| (Storage >= EValueKind::U8 && Storage <= EValueKind::U64 && !UnsignedFits(Storage, Value.Unsigned)))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::EnumRange, Path);
				break;
			}
			case EValueKind::String:
				if (Value.Text.size() > DastMaximumStringBytes || !IsValidUtf8(Value.Text))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::InvalidString, std::move(Path));
				break;
			case EValueKind::SoftReference:
			{
				if (Value.Text.empty()) break;
				FSoftObjectPath ObjectPath;
				if (!FSoftObjectPath::TryCreate(Value.Text, ObjectPath))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::InvalidSoftPath, std::move(Path));
				[[fallthrough]];
			}
			case EValueKind::Name:
				if (!AddName(Frozen.Names, Value.Text, Diagnostic, Path)) return false;
				break;
			case EValueKind::HardReference:
			{
				int64 Ignored = 0;
				if (!RemapIndex(Frozen, Value.Reference, Ignored, Diagnostic, Path)) return false;
				break;
			}
			case EValueKind::Intrinsic:
			{
				const uint64 Count = Type.Parameter == 1 ? 2 : Type.Parameter == 2 ? 3
					: (Type.Parameter == 3 || Type.Parameter == 4 || Type.Parameter == 6) ? 4
					: Type.Parameter == 5 ? 10 : 0;
				if (Value.ComponentBits.size() != Count)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::IntrinsicComponentCount, std::move(Path));
				break;
			}
			case EValueKind::Struct:
				if (Value.Baseline == EArchiveStructBaseline::Complete
					&& Value.Elements.size() != Type.Children.size())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::MissingCompleteFields, Path);
				if (Value.Elements.size() != StructFieldTypes(Type, Value).size()
					|| Value.FieldNames.size() != Value.Elements.size()
					|| (!Value.Provenances.empty() && Value.Provenances.size() != Value.Elements.size()))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::StructDescriptor, std::move(Path));
				if (Value.Elements.empty() && !bTypeRelative) break;
				{
					const uint32 StructSchemaId = FindSchemaId(Frozen, Type.QualifiedName);
					if (!StructSchemaId)
						return Fail(Diagnostic, EPackageWriterFailure::InvalidType, EPackageWriterReason::MissingStructSchema, Path);
					const auto& Schema = Frozen.Schemas[StructSchemaId - 1];
					if (bTypeRelative)
					{
						for (const auto& Field : Schema.Fields)
							if (ContainsHardReferenceType(Field.Type) && !std::ranges::contains(Value.FieldNames, Field.Name))
								return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
									EPackageWriterReason::MissingHardReferenceFields, Path);
					}
					std::vector<size_t> Order(Value.Elements.size());
					std::iota(Order.begin(), Order.end(), 0);
					std::ranges::sort(Order, [&](size_t A, size_t B)
					{ return BytewiseLess(Value.FieldNames[A], Value.FieldNames[B]); });
					for (size_t Position = 0; Position < Order.size(); ++Position)
					{
						const size_t Index = Order[Position];
						if (!Value.Provenances.empty() && Value.Provenances[Index] > EPropertyProvenance::Forced)
							return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::StructDescriptor, Path);
						if (Position != 0 && Value.FieldNames[Order[Position - 1]] == Value.FieldNames[Index])
							return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
								EPackageWriterReason::DuplicateStructField, Path);
						const uint32 StructFieldId = FindFieldId(Schema, Value.FieldNames[Index]);
						if (!StructFieldId || Schema.Fields[StructFieldId - 1].Type != StructFieldTypes(Type, Value)[Index])
							return Fail(Diagnostic, EPackageWriterFailure::InvalidType, EPackageWriterReason::StructFieldType, Path);
						if (!CollectValue(Frozen, StructFieldTypes(Type, Value)[Index], Value.Elements[Index], ExportId,
							SchemaId, FieldId, Path + "." + Value.FieldNames[Index], Depth + 1, Diagnostic,
							Value.Baseline != EArchiveStructBaseline::Complete && (Value.Provenances.empty()
								|| Value.Provenances[Index] != EPropertyProvenance::Forced),
							bAllowTypeDefault && Value.Baseline != EArchiveStructBaseline::Complete
								&& (Value.Provenances.empty() || Value.Provenances[Index] != EPropertyProvenance::Forced),
							bTypeRelative)) return false;
					}
				}
				break;
			case EValueKind::FixedArray:
				if (Value.Elements.size() != Type.Parameter)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::FixedArrayCount, std::move(Path));
				[[fallthrough]];
			case EValueKind::Array:
				if (Value.Elements.size() > DastMaximumContainerElements)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						EPackageWriterReason::ArrayLimit, std::move(Path));
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!CollectValue(Frozen, Type.Children.front(), Value.Elements[Index], ExportId,
						SchemaId, FieldId, Path + "[" + std::to_string(Index) + "]", Depth + 1, Diagnostic, false, bAllowTypeDefault)) return false;
				break;
			case EValueKind::Map:
				if ((Value.Elements.size() % 2) != 0 || Value.Elements.size() / 2 > DastMaximumContainerElements)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::MapCount, std::move(Path));
				{
					struct FEntry { size_t Index; FByteBuffer Token; };
					std::vector<FEntry> Entries;
					for (size_t Index = 0; Index < Value.Elements.size(); Index += 2)
					{
						FByteBuffer Token;
						if (const auto Result = BuildCanonicalMapKeyToken(Type.Children[0], Value.Elements[Index], Token); !Result)
							return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::CanonicalKeyRejected, Path, ToString(Result.error()));
						Entries.push_back({Index, std::move(Token)});
					}
					std::ranges::sort(Entries, [](const FEntry& A, const FEntry& B) { return A.Token < B.Token; });
					for (size_t Position = 0; Position < Entries.size(); ++Position)
					{
						if (Position != 0 && Entries[Position - 1].Token == Entries[Position].Token)
							return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
								EPackageWriterReason::DuplicateMapKey, Path);
						const size_t Index = Entries[Position].Index;
						const std::string EntryPath = Path + "[" + std::to_string(Position) + "]";
						if (!CollectValue(Frozen, Type.Children[0], Value.Elements[Index], ExportId,
							SchemaId, FieldId, EntryPath + ".Key", Depth + 1, Diagnostic)
							|| !CollectValue(Frozen, Type.Children[1], Value.Elements[Index + 1], ExportId,
							SchemaId, FieldId, EntryPath + ".Value", Depth + 1, Diagnostic, false, bAllowTypeDefault)) return false;
					}
				}
				break;
			case EValueKind::Bytes:
				if (Value.Bytes.size() > DastMaximumPackageBytes)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						EPackageWriterReason::BlobLimit, std::move(Path));
				break;
			case EValueKind::BulkData:
			{
				const uint64 BulkSize = Value.bBulkPayloadAvailable
					? Value.Bytes.size() : Value.BulkStoredSize;
				if (Value.BulkStorage == EBulkStorageKind::Unset || Value.BulkElementSize == 0
					|| Value.BulkAlignment == 0 || Value.BulkAlignment > 4096
					|| (Value.BulkAlignment & (Value.BulkAlignment - 1)) != 0
					|| BulkSize > DastMaximumBulkBytes
					|| (BulkSize % Value.BulkElementSize) != 0
					|| (!Value.bBulkPayloadAvailable
						&& (Value.BulkStorage != EBulkStorageKind::External
							|| !Value.Bytes.empty() || Value.BulkContentHash.IsZero())))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidBulkData,
						EPackageWriterReason::InvalidBulkDescriptor, std::move(Path));
				Frozen.BulkValues.push_back({&Value, ExportId, SchemaId, FieldId, std::move(Path)});
				break;
			}
			default: break;
			}
			return true;
		}

		auto Freeze(const FLinkerTables& Linker, FFrozenPackage& Out,
			FPackageWriterResult* Diagnostic) -> bool
		{
			if (Linker.FormatVersion != DastV12FormatVersion)
				return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::UnsupportedVersion);
			FFrozenPackage Frozen;
			Frozen.Source = &Linker;
			if (Linker.Imports.size() > DastMaximumTableEntries
				|| Linker.Exports.size() > DastMaximumTableEntries
				|| Linker.Schemas.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::TableLimit);

			if (!Linker.Summary.PackagePath.IsValid()
					|| !AddName(Frozen.Names, Linker.Summary.PackagePath.ToString(), Diagnostic,
						"Summary.PackagePath")) return false;
				for (const FPackageSummary::FTopLevelAsset& Asset : Linker.Summary.TopLevelAssets)
				{
					if (!Asset.Export.IsExport() || Asset.Export.GetTableIndex() >= Linker.Exports.size()
						|| !Asset.AssetPath.IsValid()
						|| Asset.AssetPath.GetPackagePath().GetView() != Linker.Summary.PackagePath.GetView()
						|| Asset.ClassName.empty() || !Asset.AssetBundleData.IsValid())
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::InvalidTopLevelAsset, "Summary.TopLevelAssets");
					}
					const FPackageExport& Export = Linker.Exports[Asset.Export.GetTableIndex()];
					if (!Export.Outer.IsNull() || Export.ObjectName != Asset.AssetPath.GetAssetName()
						|| Export.ClassName != Asset.ClassName)
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::TopLevelExportMismatch,
							Asset.AssetPath.ToString());
					}
					if (Asset.RedirectDestination.IsPackage())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
							EPackageWriterReason::InvalidSoftPath, "Summary.TopLevelAssets.RedirectDestination");
					if (!AddName(Frozen.Names, Asset.AssetPath.ToString(), Diagnostic, "Summary.TopLevelAssets.AssetPath")
						|| !AddName(Frozen.Names, Asset.ClassName, Diagnostic, "Summary.TopLevelAssets.ClassName")
						|| !AddName(Frozen.Names, Asset.RedirectDestination.ToString(), Diagnostic,
							"Summary.TopLevelAssets.RedirectDestination", !Asset.RedirectDestination.IsValid())) return false;
				}
				for (const FPackagePath& Path : Linker.Summary.HardPackageDependencies)
					if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
						"Summary.HardPackageDependencies")) return false;
			for (const FPackagePath& Path : Linker.Summary.SoftPackageDependencies)
				if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
					"Summary.SoftPackageDependencies")) return false;
			for (const std::string& Name : Linker.Summary.SearchableNames)
				if (!AddName(Frozen.Names, Name, Diagnostic, "Summary.SearchableNames")) return false;
			for (const FPackagePath& Path : Linker.Summary.BuildPackageDependencies)
				if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
					"Summary.BuildPackageDependencies")) return false;
			for (const std::string& Name : Linker.Names)
				if (!AddName(Frozen.Names, Name, Diagnostic, "Names")) return false;

			// Imports have no outer. Sort by their serialized bytes already in the name table.
			const size_t ImportStart = Frozen.Names.size();
			for (size_t Index = 0; Index < Linker.Imports.size(); ++Index)
			{
				const FPackageImport& Import = Linker.Imports[Index];
				if (!Import.Outer.IsNull())
				{
					std::string Ignored;
					const auto Outer = Linker.TryResolvePath(Import.Outer, Ignored);
					return Fail(Diagnostic, !Outer && Outer.error().Code != ELinkerError::OuterCycle
						? EPackageWriterFailure::InvalidIndex : EPackageWriterFailure::InvalidTopology,
						EPackageWriterReason::UnresolvedTablePath, "Imports[" + std::to_string(Index) + "]",
						Outer ? std::string{} : ToString(Outer.error()));
				}
				if (!Import.ObjectPath.IsValid() || Import.ObjectPath.IsPackage())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex, EPackageWriterReason::UnresolvedTablePath,
						"Imports[" + std::to_string(Index) + "]");
				if (!AddName(Frozen.Names, Import.ObjectPath.ToString(), Diagnostic, "Imports.ObjectPath")) return false;
			}
			Frozen.ImportOrder.resize(Linker.Imports.size());
			std::iota(Frozen.ImportOrder.begin(), Frozen.ImportOrder.end(), 0u);
			const auto ImportPath = [&](uint32 Index) -> const std::string& { return Frozen.Names[ImportStart + Index]; };
			std::ranges::sort(Frozen.ImportOrder, BytewiseLess, ImportPath);
			Frozen.ImportRemap.resize(Linker.Imports.size());
			for (uint32 Index = 0; Index < Frozen.ImportOrder.size(); ++Index)
			{
				const uint32 OldIndex = Frozen.ImportOrder[Index];
				if (Index && ImportPath(Frozen.ImportOrder[Index - 1]) == ImportPath(OldIndex))
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateImport, ImportPath(OldIndex));
				Frozen.ImportRemap[OldIndex] = Index;
			}
			for (const FPackageImport& Import : Linker.Imports)
				if (!AddName(Frozen.Names, Import.ClassName, Diagnostic, "Imports.ClassName", true)) return false;

			if (!ResolveExportPaths(Linker, Frozen.ExportPaths, Diagnostic)) return false;
			for (const FPackageExport& Export : Linker.Exports)
				if (!AddName(Frozen.Names, Export.ObjectName, Diagnostic, "Exports.ObjectName")
					|| !AddName(Frozen.Names, Export.ClassName, Diagnostic, "Exports.ClassName")) return false;

			Frozen.ExportOrder.resize(Linker.Exports.size());
			std::iota(Frozen.ExportOrder.begin(), Frozen.ExportOrder.end(), 0u);
			std::ranges::sort(Frozen.ExportOrder, [&](uint32 Left, uint32 Right)
			{ return BytewiseLess(Frozen.ExportPaths[Left], Frozen.ExportPaths[Right]); });
			Frozen.ExportRemap.resize(Linker.Exports.size());
			for (uint32 NewIndex = 0; NewIndex < Frozen.ExportOrder.size(); ++NewIndex)
				Frozen.ExportRemap[Frozen.ExportOrder[NewIndex]] = NewIndex;
			for (size_t Index = 1; Index < Frozen.ExportOrder.size(); ++Index)
				if (Frozen.ExportPaths[Frozen.ExportOrder[Index - 1]] == Frozen.ExportPaths[Frozen.ExportOrder[Index]])
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateExport, Frozen.ExportPaths[Frozen.ExportOrder[Index]]);
			{
				std::unordered_set<uint32> RecordedExports;
				std::unordered_set<FTopLevelAssetPath> RecordedPaths;
				for (const FPackageSummary::FTopLevelAsset& Asset : Linker.Summary.TopLevelAssets)
				{
					if (!RecordedExports.insert(Asset.Export.GetTableIndex()).second
						|| !RecordedPaths.insert(Asset.AssetPath).second)
					{
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateTopLevelAsset, Asset.AssetPath.ToString());
					}
				}
				for (uint32 ExportIndex = 0; ExportIndex < Linker.Exports.size(); ++ExportIndex)
					if (Linker.Exports[ExportIndex].Outer.IsNull()
						&& !RecordedExports.contains(ExportIndex))
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::MissingTopLevelAsset,
							Linker.Exports[ExportIndex].ObjectName);
					}
			}

			Frozen.Schemas = Linker.Schemas;
			for (FSerializedSchema& Schema : Frozen.Schemas)
			{
				if (!AddName(Frozen.Names, Schema.QualifiedName, Diagnostic, "Schemas.QualifiedName")) return false;
				std::ranges::sort(Schema.Fields, [](const FSerializedField& A, const FSerializedField& B)
				{ return BytewiseLess(A.Name, B.Name); });
				for (size_t Index = 0; Index < Schema.Fields.size(); ++Index)
				{
					FSerializedField& Field = Schema.Fields[Index];
					if (!AddName(Frozen.Names, Field.Name, Diagnostic, Schema.QualifiedName)
						|| !CollectType(Field.Type, Frozen.Types, Frozen.Names, Diagnostic, Schema.QualifiedName)) return false;
					if (Index != 0 && Schema.Fields[Index - 1].Name == Field.Name)
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateSchemaField, Schema.QualifiedName + "." + Field.Name);
				}
			}
			std::ranges::sort(Frozen.Schemas, [](const FSerializedSchema& A, const FSerializedSchema& B)
			{ return BytewiseLess(A.QualifiedName, B.QualifiedName); });
			for (size_t Index = 1; Index < Frozen.Schemas.size(); ++Index)
				if (Frozen.Schemas[Index - 1].QualifiedName == Frozen.Schemas[Index].QualifiedName)
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateSchema, Frozen.Schemas[Index].QualifiedName);

			for (const FSerializedType& Type : Linker.Types)
				if (!CollectType(Type, Frozen.Types, Frozen.Names, Diagnostic, "Types")) return false;
			std::ranges::sort(Frozen.Types);
			Frozen.Types.erase(std::unique(Frozen.Types.begin(), Frozen.Types.end()), Frozen.Types.end());
			if (Frozen.Types.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::TypeTableLimit);

			if (Linker.CustomVersions.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::CustomVersionLimit, "CustomVersions");
			Frozen.CustomVersions = Linker.CustomVersions;
			for (const auto& Version : Frozen.CustomVersions)
				if (!Version.Guid.IsValid() || Version.Version < 0)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::InvalidCustomVersion, "CustomVersions");
			std::ranges::sort(Frozen.CustomVersions, [](const FCustomVersion& A, const FCustomVersion& B)
			{ return std::tie(A.Guid.A, A.Guid.B, A.Guid.C, A.Guid.D)
				< std::tie(B.Guid.A, B.Guid.B, B.Guid.C, B.Guid.D); });
			for (size_t Index = 1; Index < Frozen.CustomVersions.size(); ++Index)
				if (Frozen.CustomVersions[Index - 1].Guid == Frozen.CustomVersions[Index].Guid)
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateCustomVersion, "CustomVersions");

			for (uint32 NewExport = 0; NewExport < Frozen.ExportOrder.size(); ++NewExport)
			{
				const uint32 OldExport = Frozen.ExportOrder[NewExport];
				const FPackageExport& Export = Linker.Exports[OldExport];
				if (Export.Properties.size() > DastMaximumTableEntries)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::TableLimit);
				std::vector<const FPropertyTag*> Properties;
				for (const FPropertyTag& Property : Export.Properties) Properties.push_back(&Property);
				std::ranges::sort(Properties, [](const FPropertyTag* A, const FPropertyTag* B)
				{ return CompareIdentity({{A->DeclaringType, B->DeclaringType}, {A->FieldName, B->FieldName}}) < 0; });
				for (size_t PropertyIndex = 0; PropertyIndex < Properties.size(); ++PropertyIndex)
				{
					const FPropertyTag& Property = *Properties[PropertyIndex];
					const std::string Path = Frozen.ExportPaths[OldExport] + "."
						+ Property.DeclaringType + "." + Property.FieldName;
					if (Property.Provenance > EPropertyProvenance::Forced)
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::PropertySchemaMismatch, Path);
					if (!Property.Payload.empty())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
							EPackageWriterReason::OpaqueProperty, Path);
					if (PropertyIndex != 0 && Properties[PropertyIndex - 1]->DeclaringType == Property.DeclaringType
						&& Properties[PropertyIndex - 1]->FieldName == Property.FieldName)
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateProperty, Path);
					const uint32 SchemaId = FindSchemaId(Frozen, Property.DeclaringType);
					if (SchemaId == 0)
						return Fail(Diagnostic, EPackageWriterFailure::ManifestMismatch,
							EPackageWriterReason::MissingPropertySchema, Path);
					const FSerializedSchema& Schema = Frozen.Schemas[SchemaId - 1];
					const uint32 FieldId = FindFieldId(Schema, Property.FieldName);
					if (!FieldId || Schema.Fields[FieldId - 1].Type != Property.Type)
						return Fail(Diagnostic, EPackageWriterFailure::ManifestMismatch,
							EPackageWriterReason::PropertySchemaMismatch, Path);
					if (!CollectValue(Frozen, Property.Type, Property.Value, NewExport + 1,
						SchemaId, FieldId, Path, 0, Diagnostic,
						Export.bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced,
						Export.bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced)) return false;
				}
			}

			for (const FBulkOccurrence& Bulk : Frozen.BulkValues)
				if (!AddName(Frozen.Names, Bulk.LogicalPath, Diagnostic, "BulkData.LogicalPath")) return false;
			std::ranges::sort(Frozen.Names, BytewiseLess);
			Frozen.Names.erase(std::unique(Frozen.Names.begin(), Frozen.Names.end()), Frozen.Names.end());
			if (Frozen.Names.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::NameTableLimit);

			Out = std::move(Frozen);
			return true;
		}

		auto WriteValue(FBinaryWriter& Writer, const FFrozenPackage& Frozen,
			const FSerializedType& Type, const FSerializedValue& Value, size_t& BulkCursor,
			std::string_view Path, uint32 Depth, FPackageWriterResult* Diagnostic) -> bool
		{
			if (Depth > DastMaximumValueDepth)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::EmissionDepth, std::string(Path));
			Writer.WriteU8(static_cast<uint8>(Type.Kind) + 1);
			switch (Type.Kind)
			{
			case EValueKind::Bool: Writer.WriteU8(Value.Bool ? 1 : 0); break;
			case EValueKind::I8: case EValueKind::I16: case EValueKind::I32: case EValueKind::I64:
				Writer.WriteVarInt(Value.Signed); break;
			case EValueKind::U8: case EValueKind::U16: case EValueKind::U32: case EValueKind::U64:
				Writer.WriteVarUInt(Value.Unsigned); break;
			case EValueKind::F32: Writer.WriteU32(CanonicalFloat32(static_cast<uint32>(Value.FloatingBits))); break;
			case EValueKind::F64: Writer.WriteU64(CanonicalFloat64(Value.FloatingBits)); break;
			case EValueKind::String: Writer.WriteString(Value.Text); break;
			case EValueKind::Name:
				Writer.WriteVarUInt(FindNameId(Frozen, Value.Text)); Writer.WriteVarUInt(Value.NameNumber); break;
			case EValueKind::Guid: Writer.WriteGuid(Value.Guid); break;
			case EValueKind::Enum:
				if (Type.Parameter >= uint64(EValueKind::I8) && Type.Parameter <= uint64(EValueKind::I64))
					Writer.WriteVarInt(Value.Signed);
				else Writer.WriteVarUInt(Value.Unsigned);
				break;
			case EValueKind::Intrinsic:
				Writer.WriteVarUInt(Value.ComponentBits.size());
				for (uint64 Bits : Value.ComponentBits)
					if (Type.Parameter == 6) Writer.WriteU32(CanonicalFloat32(static_cast<uint32>(Bits)));
					else Writer.WriteU64(CanonicalFloat64(Bits));
				break;
			case EValueKind::Struct:
			{
				std::vector<size_t> Order(Value.Elements.size());
				std::iota(Order.begin(), Order.end(), 0);
				std::ranges::sort(Order, [&](size_t A, size_t B)
				{ return BytewiseLess(Value.FieldNames[A], Value.FieldNames[B]); });
				for (size_t Index = 1; Index < Order.size(); ++Index)
					if (Value.FieldNames[Order[Index - 1]] == Value.FieldNames[Order[Index]])
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateStructField, std::string(Path));
				Writer.WriteU8(uint8(Value.Baseline));
				Writer.WriteVarUInt(Order.size());
				for (size_t Index : Order)
				{
					Writer.WriteVarUInt(FindNameId(Frozen, Value.FieldNames[Index]));
					Writer.WriteVarUInt(FindTypeId(Frozen, StructFieldTypes(Type, Value)[Index]));
					Writer.WriteU8(static_cast<uint8>(Value.Provenances.empty()
						? EPropertyProvenance::Implicit : Value.Provenances[Index]));
					if (!WriteValue(Writer, Frozen, StructFieldTypes(Type, Value)[Index], Value.Elements[Index], BulkCursor,
						std::string(Path) + "." + Value.FieldNames[Index], Depth + 1, Diagnostic)) return false;
				}
				break;
			}
			case EValueKind::FixedArray:
			case EValueKind::Array:
				Writer.WriteVarUInt(Value.Elements.size());
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!WriteValue(Writer, Frozen, Type.Children.front(), Value.Elements[Index], BulkCursor,
						std::string(Path) + "[" + std::to_string(Index) + "]", Depth + 1, Diagnostic)) return false;
				break;
			case EValueKind::Map:
			{
				struct FEntry { size_t Index; FByteBuffer Token; };
				std::vector<FEntry> Entries;
				for (size_t Index = 0; Index < Value.Elements.size(); Index += 2)
				{
					FByteBuffer Token;
					if (const auto Result = BuildCanonicalMapKeyToken(Type.Children[0], Value.Elements[Index], Token); !Result)
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::CanonicalKeyRejected, std::string(Path), ToString(Result.error()));
					Entries.push_back({Index, std::move(Token)});
				}
				std::ranges::sort(Entries, [](const FEntry& A, const FEntry& B) { return A.Token < B.Token; });
				for (size_t Index = 1; Index < Entries.size(); ++Index)
					if (Entries[Index - 1].Token == Entries[Index].Token)
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateMapKey, std::string(Path));
				Writer.WriteVarUInt(Entries.size());
				for (size_t Position = 0; Position < Entries.size(); ++Position)
				{
					const FEntry& Entry = Entries[Position];
					const std::string EntryPath = std::string(Path) + "[" + std::to_string(Position) + "]";
					if (!WriteValue(Writer, Frozen, Type.Children[0], Value.Elements[Entry.Index], BulkCursor,
						EntryPath + ".Key", Depth + 1, Diagnostic)
						|| !WriteValue(Writer, Frozen, Type.Children[1], Value.Elements[Entry.Index + 1], BulkCursor,
						EntryPath + ".Value", Depth + 1, Diagnostic)) return false;
				}
				break;
			}
			case EValueKind::HardReference:
			{
				int64 Index = 0;
				if (!RemapIndex(Frozen, Value.Reference, Index, Diagnostic, Path)) return false;
				Writer.WriteVarInt(Index);
				break;
			}
			case EValueKind::SoftReference: Writer.WriteVarUInt(FindNameId(Frozen, Value.Text)); break;
			case EValueKind::Byte:
				if (Value.Unsigned > 255) return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
					EPackageWriterReason::ByteRange, std::string(Path));
				Writer.WriteU8(static_cast<uint8>(Value.Unsigned)); break;
			case EValueKind::Bytes:
				Writer.WriteVarUInt(Value.Bytes.size()); Writer.WriteBytes(Value.Bytes); break;
			case EValueKind::BulkData:
				if (BulkCursor >= Frozen.BulkValues.size()
					|| Frozen.BulkValues[BulkCursor].Value != &Value
					|| Frozen.BulkValues[BulkCursor].LogicalPath != Path)
					return Fail(Diagnostic, EPackageWriterFailure::ManifestMismatch,
						EPackageWriterReason::BulkOrder, std::string(Path));
				Writer.WriteVarUInt(++BulkCursor);
				break;
			}
			return !Writer.HasError() || Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
				EPackageWriterReason::ValueSectionLimit, std::string(Path));
		}

		auto AlignPayload(FByteBuffer& Bytes, uint32 Alignment,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			const uint64 Current = Bytes.size();
			const uint64 Mask = Alignment - 1;
			if (Current > std::numeric_limits<uint64>::max() - Mask)
				return Fail(Diagnostic, EPackageWriterFailure::ArithmeticOverflow,
					EPackageWriterReason::BulkAlignmentOverflow, std::string(Path));
			const uint64 Aligned = (Current + Mask) & ~Mask;
			if (Aligned > DastMaximumBulkBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::BulkPaddingLimit, std::string(Path));
			Bytes.resize(static_cast<size_t>(Aligned), std::byte{0});
			return true;
		}

		auto AlignPayloadExtent(uint64& Extent, uint32 Alignment,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			const uint64 Mask = Alignment - 1;
			if (Extent > std::numeric_limits<uint64>::max() - Mask)
				return Fail(Diagnostic, EPackageWriterFailure::ArithmeticOverflow,
					EPackageWriterReason::BulkAlignmentOverflow, std::string(Path));
			Extent = (Extent + Mask) & ~Mask;
			return Extent <= DastMaximumBulkBytes || Fail(Diagnostic,
				EPackageWriterFailure::LimitExceeded,
				EPackageWriterReason::BulkPaddingLimit, std::string(Path));
		}

		struct FPlacedBulk
		{
			const FBulkOccurrence* Occurrence = nullptr;
			uint64 Offset = 0;
			FXxHash128 Hash;
		};

		auto PlaceBulk(const FFrozenPackage& Frozen, FByteBuffer& Inline,
			FByteBuffer* External, uint64& ExternalExtent,
			std::vector<FPlacedBulk>& Placed,
			FPackageWriterResult* Diagnostic) -> bool
		{
			for (const FBulkOccurrence& Bulk : Frozen.BulkValues)
			{
				const FSerializedValue& Value = *Bulk.Value;
				const uint64 BulkSize = Value.bBulkPayloadAvailable
					? Value.Bytes.size() : Value.BulkStoredSize;
				const FXxHash128 BulkHash = Value.bBulkPayloadAvailable
					? FXxHash128::HashBuffer(Value.Bytes) : Value.BulkContentHash;
				if (Value.BulkStorage == EBulkStorageKind::Inline)
				{
					if (!Value.bBulkPayloadAvailable
						|| !AlignPayload(Inline, Value.BulkAlignment, Diagnostic, Bulk.LogicalPath)) return false;
					const uint64 Offset = Inline.size();
					if (BulkSize > DastMaximumBulkBytes - Inline.size())
						return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
							EPackageWriterReason::BulkSegmentLimit, Bulk.LogicalPath);
					Inline.insert(Inline.end(), Value.Bytes.begin(), Value.Bytes.end());
					Placed.push_back({&Bulk, Offset, BulkHash});
					continue;
				}

				if (!AlignPayloadExtent(ExternalExtent, Value.BulkAlignment,
						Diagnostic, Bulk.LogicalPath)
					|| BulkSize > DastMaximumBulkBytes - ExternalExtent)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						EPackageWriterReason::BulkSegmentLimit, Bulk.LogicalPath);
				const uint64 Offset = ExternalExtent;
				ExternalExtent += BulkSize;
				if (External)
				{
					if (!Value.bBulkPayloadAvailable) return Fail(Diagnostic,
						EPackageWriterFailure::InvalidBulkData,
						EPackageWriterReason::MissingBulkPayload,
						Bulk.LogicalPath);
					External->resize(static_cast<size_t>(Offset), std::byte{0});
					External->insert(External->end(), Value.Bytes.begin(), Value.Bytes.end());
				}
				Placed.push_back({&Bulk, Offset, BulkHash});
			}
			return true;
		}

		auto WriteRecord(FBinaryWriter& Destination, const std::function<void(FBinaryWriter&)>& Body,
			FPackageWriterResult* Diagnostic) -> bool
		{
			FBinaryWriter Record({DastMaximumPackageBytes, DastMaximumStringBytes});
			Body(Record);
			if (Record.HasError())
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::RecordLimit);
			Destination.WriteVarUInt(Record.Tell());
			Destination.WriteBytes(Record.GetBytes());
			return !Destination.HasError();
		}

		auto EncodeSections(const FFrozenPackage& Frozen, std::vector<FSection>& Sections,
			FByteBuffer* External, uint64 BoundExternalExtent,
			FXxHash128 BoundExternalHash, FPackageWriterResult* Diagnostic, FPackageRegistryData* Registry = nullptr) -> bool
		{
			FByteBuffer Inline;
			std::vector<FPlacedBulk> Placed;
			uint64 ExternalExtent = 0;
			if (!PlaceBulk(Frozen, Inline, External, ExternalExtent, Placed, Diagnostic)) return false;
			const FXxHash128 ExternalHash = External
				? (External->empty() ? FXxHash128{} : FXxHash128::HashBuffer(*External))
				: BoundExternalHash;
			if ((!External && ExternalExtent != BoundExternalExtent)
				|| (ExternalExtent == 0) != ExternalHash.IsZero())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidBulkData,
					EPackageWriterReason::BulkBindingMismatch);

			auto MakeWriter = [] { return std::make_unique<FBinaryWriter>(
				FBinaryCursorLimits{DastMaximumPackageBytes, DastMaximumStringBytes}); };
			auto Publish = [&](EDastSection Kind, std::unique_ptr<FBinaryWriter> Writer) -> bool
			{
				if (Writer->HasError()) return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::SectionLimit);
				Sections.push_back({Kind, Writer->TakeBytes()});
				return true;
			};

			const auto& Summary = Frozen.Source->Summary;
			if (Registry)
			{
				Registry->PackagePath = Summary.PackagePath;
				Registry->ExportCount = static_cast<uint32>(Frozen.ExportOrder.size());
				Registry->TopLevelAssets.reserve(Summary.TopLevelAssets.size());
				Registry->ExternalBulkBytes = ExternalExtent;
				Registry->ExternalBulkHash = ExternalHash;
			}
			auto Writer = MakeWriter();
			Writer->WriteU32(DastRegistryVersion);
			{
				Writer->WriteVarUInt(Frozen.ExportOrder.size());
				std::vector<const FPackageSummary::FTopLevelAsset*> Assets;
				for (const FPackageSummary::FTopLevelAsset& Asset : Summary.TopLevelAssets)
					Assets.push_back(&Asset);
				std::ranges::sort(Assets, [](const auto* Left, const auto* Right) {
					// All assets share the exact package prefix. DAST orders the remaining bytes.
					return BytewiseLess(Left->AssetPath.GetAssetName(), Right->AssetPath.GetAssetName());
				});
				Writer->WriteVarUInt(Assets.size());
				for (const FPackageSummary::FTopLevelAsset* Asset : Assets)
				{
					int64 Export = 0;
					if (!RemapIndex(Frozen, Asset->Export, Export, Diagnostic,
						"Summary.TopLevelAssets.Export") || Export <= 0) return false;
					Writer->WriteVarUInt(static_cast<uint64>(Export));
					Writer->WriteVarUInt(FindNameId(Frozen, Asset->AssetPath.ToString()));
					Writer->WriteVarUInt(FindNameId(Frozen, Asset->ClassName));
					Writer->WriteVarUInt(FindNameId(Frozen, Asset->RedirectDestination.ToString()));

					if (!WriteAssetManagementMetadata(*Writer, Asset->PrimaryAssetId, Asset->AssetBundleData))
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
							EPackageWriterReason::InvalidTopLevelAsset, "Registry.ManagementMetadata");
					if (Registry)
						Registry->TopLevelAssets.push_back({
							.ExportId = static_cast<uint32>(Export),
							.AssetPath = Asset->AssetPath,
							.AssetClassName = Asset->ClassName,
							.RedirectDestination = Asset->RedirectDestination,
							.PrimaryAssetId = Asset->PrimaryAssetId.IsValid() ? Asset->PrimaryAssetId : FPrimaryAssetId{},
							.AssetBundleData = Asset->AssetBundleData});
				}
			}
			// Name IDs encode byte order. Keep the typed source alongside each ID so
			// the file and the optional projection share the same sort and deduplication.
			auto WriteList = [&]<typename T>(const std::vector<T>& Values, std::vector<T> FPackageRegistryData::* Field)
			{
				using FEntry = std::pair<uint32, const T*>;
				std::vector<FEntry> Entries;
				Entries.reserve(Values.size());
				for (const T& Value : Values)
				{
					if constexpr (std::is_same_v<T, FPackagePath>)
						Entries.emplace_back(FindNameId(Frozen, Value.GetView()), &Value);
					else
						Entries.emplace_back(FindNameId(Frozen, Value), &Value);
				}
				std::ranges::sort(Entries, {}, &FEntry::first);
				const auto Tail = std::ranges::unique(Entries, {}, &FEntry::first);
				Entries.erase(Tail.begin(), Tail.end());
				Writer->WriteVarUInt(Entries.size());
				if (Registry) (Registry->*Field).reserve(Entries.size());
				for (const auto& [Id, Value] : Entries)
				{
					Writer->WriteVarUInt(Id);
					if (Registry) (Registry->*Field).push_back(*Value);
				}
			};
			WriteList(Summary.HardPackageDependencies, &FPackageRegistryData::HardPackageReferences);
			WriteList(Summary.SoftPackageDependencies, &FPackageRegistryData::SoftPackageReferences);
			WriteList(Summary.SearchableNames, &FPackageRegistryData::SearchableNames);
			WriteList(Summary.BuildPackageDependencies, &FPackageRegistryData::BuildPackageReferences);
			Writer->WriteU64(ExternalExtent);
			Writer->WriteHash128(ExternalHash);
			if (!Publish(EDastSection::Registry, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion); Writer->WriteVarUInt(Frozen.Names.size());
			for (const std::string& Name : Frozen.Names) Writer->WriteString(Name);
			if (!Publish(EDastSection::Names, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion); Writer->WriteVarUInt(Frozen.ImportOrder.size());
			for (uint32 OldIndex : Frozen.ImportOrder)
			{
				const FPackageImport& Import = Frozen.Source->Imports[OldIndex];
				Writer->WriteVarUInt(FindNameId(Frozen, Import.ObjectPath.ToString()));
				Writer->WriteVarUInt(0);
				Writer->WriteVarUInt(FindNameId(Frozen, Import.ClassName));
				Writer->WriteVarInt(0); // Imports always have a null outer.
			}
			if (!Publish(EDastSection::Imports, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastExportTableVersion); Writer->WriteVarUInt(Frozen.ExportOrder.size());
			for (uint32 OldIndex : Frozen.ExportOrder)
			{
				const FPackageExport& Export = Frozen.Source->Exports[OldIndex];
				Writer->WriteVarUInt(FindNameId(Frozen, Export.ObjectName));
				Writer->WriteVarUInt(FindNameId(Frozen, Export.ClassName));
				int64 Outer = 0; if (!RemapIndex(Frozen, Export.Outer, Outer, Diagnostic, "Exports.Outer")) return false;
				Writer->WriteVarInt(Outer);
				Writer->WriteU32(static_cast<uint32>(Export.ObjectFlags & PackageLoadFlags));
			}
			if (!Publish(EDastSection::Exports, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion); Writer->WriteVarUInt(Frozen.Types.size());
			for (const FSerializedType& Type : Frozen.Types)
				if (!WriteRecord(*Writer, [&](FBinaryWriter& Record)
				{
					Record.WriteU8(static_cast<uint8>(Type.Kind) + 1);
					Record.WriteVarUInt(FindNameId(Frozen, Type.QualifiedName));
					Record.WriteVarUInt(Type.Parameter);
					Record.WriteVarUInt(Type.Children.size());
					for (const FSerializedType& Child : Type.Children) Record.WriteVarUInt(FindTypeId(Frozen, Child));
				}, Diagnostic)) return false;
			if (!Publish(EDastSection::Types, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion);
			Writer->WriteVarUInt(Frozen.CustomVersions.size());
			for (const FCustomVersion& Version : Frozen.CustomVersions)
			{
				Writer->WriteGuid(Version.Guid); Writer->WriteU32(static_cast<uint32>(Version.Version));
				// The reserved capability byte is always zero.
				Writer->WriteU8(0);
			}
			Writer->WriteVarUInt(Frozen.Schemas.size());
			for (const FSerializedSchema& Schema : Frozen.Schemas)
			{
				Writer->WriteVarUInt(FindNameId(Frozen, Schema.QualifiedName));
				Writer->WriteVarUInt(Schema.Fields.size());
				for (const FSerializedField& Field : Schema.Fields)
				{
					Writer->WriteVarUInt(FindNameId(Frozen, Field.Name));
					Writer->WriteVarUInt(FindTypeId(Frozen, Field.Type));
					Writer->WriteVarUInt(Field.AuthoredFlags);
				}
			}
			if (!Publish(EDastSection::Schemas, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion); Writer->WriteVarUInt(Frozen.ExportOrder.size());
			size_t BulkCursor = 0;
			for (uint32 NewIndex = 0; NewIndex < Frozen.ExportOrder.size(); ++NewIndex)
			{
				const uint32 OldIndex = Frozen.ExportOrder[NewIndex];
				const FPackageExport& Export = Frozen.Source->Exports[OldIndex];
				std::vector<const FPropertyTag*> Properties;
				for (const FPropertyTag& Property : Export.Properties) Properties.push_back(&Property);
				std::ranges::sort(Properties, [](const FPropertyTag* A, const FPropertyTag* B)
				{ return CompareIdentity({{A->DeclaringType, B->DeclaringType}, {A->FieldName, B->FieldName}}) < 0; });
				Writer->WriteVarUInt(NewIndex + 1);
				Writer->WriteU8(Export.bUseClassDefaults ? 1 : 0);
				Writer->WriteVarUInt(Properties.size());
				for (const FPropertyTag* Property : Properties)
				{
					const uint32 SchemaId = FindSchemaId(Frozen, Property->DeclaringType);
					Writer->WriteVarUInt(SchemaId);
					Writer->WriteVarUInt(FindFieldId(Frozen.Schemas[SchemaId - 1], Property->FieldName));
					Writer->WriteVarUInt(FindTypeId(Frozen, Property->Type));
					Writer->WriteU8(static_cast<uint8>(Property->Provenance));
					const std::string Path = Frozen.ExportPaths[OldIndex] + "."
						+ Property->DeclaringType + "." + Property->FieldName;
					if (!WriteValue(*Writer, Frozen, Property->Type, Property->Value, BulkCursor,
						Path, 0, Diagnostic)) return false;
				}
			}
			if (BulkCursor != Frozen.BulkValues.size())
				return Fail(Diagnostic, EPackageWriterFailure::ManifestMismatch,
					EPackageWriterReason::BulkCount);
			if (!Publish(EDastSection::Values, std::move(Writer))) return false;

			Writer = MakeWriter(); Writer->WriteU32(DastTableVersion); Writer->WriteVarUInt(Placed.size());
			for (const FPlacedBulk& Bulk : Placed)
			{
				const FSerializedValue& Value = *Bulk.Occurrence->Value;
				Writer->WriteVarUInt(Bulk.Occurrence->ExportId);
				Writer->WriteVarUInt(Bulk.Occurrence->SchemaId);
				Writer->WriteVarUInt(Bulk.Occurrence->FieldId);
				Writer->WriteVarUInt(FindNameId(Frozen, Bulk.Occurrence->LogicalPath));
				const uint64 BulkSize = Value.bBulkPayloadAvailable
					? Value.Bytes.size() : Value.BulkStoredSize;
				Writer->WriteU64(BulkSize); Writer->WriteHash128(Bulk.Hash);
				Writer->WriteU32(Value.BulkElementSize); Writer->WriteU32(Value.BulkAlignment);
				Writer->WriteU8(static_cast<uint8>(Value.BulkStorage));
				Writer->WriteU64(Bulk.Offset); Writer->WriteU64(BulkSize);
			}
			if (!Publish(EDastSection::BulkDirectory, std::move(Writer))) return false;

			Sections.push_back({EDastSection::InlineBulk, std::move(Inline)});
			#if DURIN_WITH_EDITORONLY_DATA
			const auto& Thumbnails = Frozen.Source->Thumbnails;
			if (!Thumbnails.empty())
			{
				FBinaryWriter Directory({DastMaximumHeaderBytes, DastMaximumStringBytes});
				FBinaryWriter Images({DastMaximumPackageBytes, DastMaximumPackageBytes});
				Directory.WriteVarUInt(Thumbnails.size());
				for (const auto& [Name, Image] : Thumbnails)
				{
					if (!std::ranges::binary_search(Frozen.ExportOrder, Name, BytewiseLess,
						[&](uint32 Index) -> const std::string& { return Frozen.ExportPaths[Index]; })
						|| (Image.Width == 0) != Image.CompressedImageData.empty()
						|| (Image.Height == 0) != Image.CompressedImageData.empty())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::RecordLimit, Name);
					Directory.WriteString(Name);
					Directory.WriteU32(Image.Width);
					Directory.WriteU32(Image.Height);
					Directory.WriteU64(Images.Tell());
					Directory.WriteU64(Image.CompressedImageData.size());
					Directory.WriteHash128(FXxHash128::HashBuffer(Image.CompressedImageData));
					Images.WriteBytes(Image.CompressedImageData);
				}
				if (Directory.HasError() || Images.HasError())
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::SectionLimit);
				Sections.push_back({EDastSection::ThumbnailDirectory, Directory.TakeBytes()});
				Sections.push_back({EDastSection::ThumbnailImages, Images.TakeBytes()});
			}
#endif
			return true;
		}

		template<std::unsigned_integral T>
		auto WriteLittleEndianAt(FByteBuffer& Bytes, uint64 Offset, T Value) -> void
		{
			for (size_t Index = 0; Index < sizeof(T); ++Index)
				Bytes[static_cast<size_t>(Offset + Index)] = static_cast<std::byte>(Value >> (Index * 8));
		}

		auto Assemble(std::vector<FSection>& Sections, FByteBuffer& Out,
			FPackageWriterResult* Diagnostic, uint32 FormatVersion,
			bool bRedirect) -> bool
		{
			uint64 Cursor = DirectoryOffset + Sections.size() * DastSectionEntryBytes;
			for (FSection& Section : Sections)
			{
				if (Section.Bytes.size() > DastMaximumPackageBytes - Cursor)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						EPackageWriterReason::PackageLimit);
				Section.Offset = Cursor;
				Section.Hash = FXxHash128::HashBuffer(Section.Bytes);
				Cursor += Section.Bytes.size();
			}
			const uint64 HeaderBytes = Sections[2].Offset + Sections[2].Bytes.size();
			if (HeaderBytes > DastMaximumHeaderBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::HeaderLimit);
			FByteBuffer Bytes(static_cast<size_t>(Cursor), std::byte{0});
			FBinaryEnvelopePreamble Preamble{
				.FormatId = DastFormatId, .FormatVersion = FormatVersion,
				.RequiredFeatures = Sections.size() == DastThumbnailSectionCount ? DastThumbnailFeature : 0u, .HeaderBytes = HeaderBytes, .FileBytes = Cursor};
			std::expected<void, EBinaryEnvelopeError> EnvelopeDiagnostic;
			if (!(EnvelopeDiagnostic = EncodeBinaryEnvelopePreamble(Preamble, std::span(Bytes).first(BinaryEnvelopePreambleBytes))))
				return Fail(Diagnostic, EPackageWriterFailure::EnvelopeFailure,
					EPackageWriterReason::EnvelopeRejected, {}, FormatEnvelopeError(EnvelopeDiagnostic.error()));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset, uint32(bRedirect ? 1 : 0));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset + 4, uint32(0));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset + 8, uint64(DirectoryOffset));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset + 16, uint32(Sections.size()));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset + 20, uint32(DastSectionEntryBytes));
			WriteLittleEndianAt(Bytes, FormatHeaderOffset + 24, uint64(0));
			for (size_t Index = 0; Index < Sections.size(); ++Index)
			{
				const FSection& Section = Sections[Index];
				const uint64 Base = DirectoryOffset + Index * DastSectionEntryBytes;
				WriteLittleEndianAt(Bytes, Base, static_cast<uint32>(Section.Kind));
				WriteLittleEndianAt(Bytes, Base + 4, uint32(1));
				WriteLittleEndianAt(Bytes, Base + 8, Section.Offset);
				WriteLittleEndianAt(Bytes, Base + 16, uint64(Section.Bytes.size()));
				WriteLittleEndianAt(Bytes, Base + 24, Section.Hash.HashLow);
				WriteLittleEndianAt(Bytes, Base + 32, Section.Hash.HashHigh);
				WriteLittleEndianAt(Bytes, Base + 40, uint64(0));
				std::copy(Section.Bytes.begin(), Section.Bytes.end(), Bytes.begin() + static_cast<ptrdiff_t>(Section.Offset));
			}
			if (!(EnvelopeDiagnostic = FinalizeBinaryEnvelopeHeader(std::span(Bytes).first(static_cast<size_t>(HeaderBytes)), Cursor, {DastMaximumHeaderBytes, DastMaximumPackageBytes})))
				return Fail(Diagnostic, EPackageWriterFailure::EnvelopeFailure,
					EPackageWriterReason::EnvelopeRejected, {}, FormatEnvelopeError(EnvelopeDiagnostic.error()));
			Out = std::move(Bytes);
			return true;
		}
	}

	static auto WritePackageInternal(const FLinkerTables& Linker,
		FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageRegistryData* OutRegistry,
		FPackageWriterResult* OutDiagnostic) -> bool
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		if (&OutPackageBytes == &OutBulkBytes)
			return Fail(OutDiagnostic, EPackageWriterFailure::AliasedOutput,
				EPackageWriterReason::AliasedOutput);
		FFrozenPackage Frozen;
		if (!Freeze(Linker, Frozen, OutDiagnostic)) return false;
		std::vector<FSection> Sections;
		FByteBuffer BulkBytes;
		FPackageRegistryData Registry;
		if (!EncodeSections(Frozen, Sections, &BulkBytes, 0, {}, OutDiagnostic,
			OutRegistry ? &Registry : nullptr)) return false;
		FByteBuffer PackageBytes;
		if (!Assemble(Sections, PackageBytes, OutDiagnostic,
			Linker.FormatVersion, false)) return false;
		if (OutRegistry) *OutRegistry = std::move(Registry);
		OutPackageBytes = std::move(PackageBytes);
		OutBulkBytes = std::move(BulkBytes);
		return true;
	}

	static auto WritePackageMainInternal(const FLinkerTables& Linker, uint64 ExternalBulkBytes,
		FXxHash128 ExternalBulkHash, FByteBuffer& OutPackageBytes,
		FPackageWriterResult* OutDiagnostic) -> bool
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		if (ExternalBulkBytes > DastMaximumBulkBytes
			|| ((ExternalBulkBytes == 0) != ExternalBulkHash.IsZero()))
			return Fail(OutDiagnostic, EPackageWriterFailure::InvalidBulkData,
				EPackageWriterReason::InvalidBulkBinding);
		FFrozenPackage Frozen;
		if (!Freeze(Linker, Frozen, OutDiagnostic)) return false;
		std::vector<FSection> Sections;
		if (!EncodeSections(Frozen, Sections, nullptr, ExternalBulkBytes,
			ExternalBulkHash, OutDiagnostic)) return false;
		FByteBuffer PackageBytes;
		if (!Assemble(Sections, PackageBytes, OutDiagnostic,
			Linker.FormatVersion, false)) return false;
		OutPackageBytes = std::move(PackageBytes);
		return true;
	}

	auto WritePackage(const FLinkerTables& Linker, FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageRegistryData* OutRegistry) -> FPackageWriterResult
	{
		FPackageWriterResult Result;
		if (!WritePackageInternal(Linker, OutPackageBytes, OutBulkBytes, OutRegistry, &Result) && Result.Succeeded())
			Result = {EPackageWriterFailure::InvalidValue, {}, EPackageWriterReason::IncompleteEncoding};
		return Result;
	}

	auto WritePackageMain(const FLinkerTables& Linker, uint64 ExternalBulkBytes,
		FXxHash128 ExternalBulkHash, FByteBuffer& OutPackageBytes) -> FPackageWriterResult
	{
		FPackageWriterResult Result;
		if (!WritePackageMainInternal(Linker, ExternalBulkBytes, ExternalBulkHash, OutPackageBytes, &Result) && Result.Succeeded())
			Result = {EPackageWriterFailure::InvalidValue, {}, EPackageWriterReason::IncompleteEncoding};
		return Result;
	}
}
