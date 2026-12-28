#include "DObject/PackageFileSummary.h"

#include "DObject/PackageFormat.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::ObjectPackage
{
	namespace
	{
		constexpr uint32 HashOffset = FPackageFileSummary::SerializedSize - 16;
		constexpr uint32 SavedOffset = HashOffset - 16;
		static_assert(DastMaximumPackageBytes <= UINT32_MAX && DastMaximumBulkBytes <= UINT32_MAX);

		// HeaderHash follows these fields and is excluded from its own input.
		template<typename F>
		auto SerializeFields(FPackageFileSummary& S, uint32& Flags, uint32& Projection, F Integer) -> void
		{
			Integer(S.FileSize);
			Integer(S.AssetRegistryDataOffset);
			Integer(S.ImportOffset);
			Integer(S.ExportOffset);
			Integer(S.ValuesOffset);
			Integer(S.ThumbnailTableOffset);
			Integer(S.ThumbnailImagesOffset);
			Integer(S.BulkDataSize);
			Integer(S.ExportCount);
			Integer(Flags);
			Integer(Projection);
			Integer(S.DependencyOffset);
			for (auto* Hash : {&S.BulkDataHash, &S.DirectoryHash, &S.ThumbnailTableHash})
			{
				Integer(Hash->HashLow);
				Integer(Hash->HashHigh);
			}
		}

		auto PayloadEnd(const FPackageFileSummary& S) -> uint32
		{
			return S.ThumbnailTableOffset ? S.ThumbnailTableOffset : S.FileSize;
		}

		auto ValidLayout(const FPackageFileSummary& S) -> bool
		{
			if (S.FileSize > DastMaximumPackageBytes || S.ImportOffset > DastMaximumHeaderBytes
				|| S.BulkDataSize > DastMaximumBulkBytes || S.ExportCount > DastMaximumTableEntries
				|| S.AssetRegistryDataOffset <= S.SerializedSize || S.ImportOffset <= S.AssetRegistryDataOffset
				|| S.ExportOffset <= S.ImportOffset || S.DependencyOffset < S.ExportOffset || S.ValuesOffset < S.DependencyOffset
				|| (S.ExportCount == 0) != (S.DependencyOffset == S.ExportOffset)
				|| (S.ExportCount == 0) != (S.ValuesOffset == S.DependencyOffset)
				|| PayloadEnd(S) < S.ValuesOffset || (S.ExportCount == 0) != (PayloadEnd(S) == S.ValuesOffset))
				return false;
			if (!S.ThumbnailTableOffset) return !S.ThumbnailImagesOffset;
			return S.ThumbnailImagesOffset > S.ThumbnailTableOffset && S.ThumbnailImagesOffset <= S.FileSize
				&& S.ThumbnailImagesOffset - S.ThumbnailTableOffset <= DastMaximumHeaderBytes;
		}

		auto HashSections(FByteView Prefix, FByteView Body) -> FXxHash128
		{
			FXxHash128Builder Builder;
			Builder.Update(Prefix);
			Builder.Update(Body);
			return Builder.Finalize();
		}
	}

	auto FPackageFileSummary::Finalize(FMutableByteView Main, FByteView Bulk) -> bool
	{
		if (Main.size() > DastMaximumPackageBytes || Bulk.size() > DastMaximumBulkBytes) return false;
		FileSize = static_cast<uint32>(Main.size());
		BulkDataSize = static_cast<uint32>(Bulk.size());
		if (!ValidLayout(*this) || EnumHasAnyFlags(PackageFlags, ~PersistentPackageFlags)) return false;
		BulkDataHash = Bulk.empty() ? FXxHash128{} : FXxHash128::HashBuffer(Bulk);
		DirectoryHash = FXxHash128::HashBuffer(Main.subspan(ImportOffset, ValuesOffset - ImportOffset));
		ThumbnailTableHash = ThumbnailTableOffset
			? FXxHash128::HashBuffer(Main.subspan(ThumbnailTableOffset, ThumbnailImagesOffset - ThumbnailTableOffset))
			: FXxHash128{};

		FBinaryWriter Writer;
		Writer.Reserve(SerializedSize);
		Writer.WriteU32(DastPackageMagic);
		Writer.WriteU32(Version);
		uint32 Flags = std::to_underlying(PackageFlags);
		uint32 Projection = bCooked ? 1u : 0u;
		SerializeFields(*this, Flags, Projection, [&](auto Value) { Writer.WriteInteger(Value); });
		if (Writer.GetBytes().size() != SavedOffset) return false;
		SavedHash = HashSections(Writer.GetBytes(), Main.subspan(SerializedSize));
		Writer.WriteHash128(SavedHash);
		if (Writer.GetBytes().size() != HashOffset) return false;
		HeaderHash = HashSections(Writer.GetBytes(), Main.subspan(SerializedSize, ImportOffset - SerializedSize));
		Writer.WriteHash128(HeaderHash);
		if (Writer.HasError()) return false;
		std::ranges::copy(Writer.GetBytes(), Main.begin());
		return true;
	}

	auto FPackageFileSummary::Read(FByteView Prefix, uint64 PhysicalSize) -> FPackageReaderResult
	{
		using E = EPackageReaderFailure;
		using R = EPackageReaderReason;
		if (Prefix.size() < 8 || Prefix.size() > PhysicalSize || PhysicalSize > DastMaximumPackageBytes)
			return {E::InvalidFormatHeader, "Summary", R::InputExtent};
		FBinaryReader Reader(Prefix.first(std::min<size_t>(Prefix.size(), SerializedSize)));
		uint32 Tag, FileVersion;
		if (!Reader.ReadU32(Tag) || Tag != DastPackageMagic || !Reader.ReadU32(FileVersion))
			return {E::InvalidFormatHeader, "Summary", R::FormatHeader};
		if (FileVersion != Version)
			return {E::InvalidFormatHeader, "Summary", R::UnsupportedVersion};
		if (Prefix.size() < SerializedSize)
			return {E::InvalidFormatHeader, "Summary", R::InputExtent};
		bool Ok = true;
		uint32 Flags = 0;
		uint32 Projection = 0;
		SerializeFields(*this, Flags, Projection, [&](auto& Value) { Ok = Ok && Reader.ReadInteger(Value); });
		// Validate all 32 wire bits before narrowing to the live flag type.
		if (!Ok || Projection > 1 || (Flags & ~static_cast<uint32>(PersistentPackageFlags)) != 0)
			return {E::InvalidFormatHeader, "Summary.PackageFlags", R::FormatHeader};
		bCooked = Projection != 0;
		PackageFlags = static_cast<EPackageFlags>(Flags);
		if (!Reader.ReadHash128(SavedHash) || !Reader.ReadHash128(HeaderHash) || !Reader.IsAtEnd() || FileSize != PhysicalSize
			|| !ValidLayout(*this) || (!ThumbnailTableOffset && !ThumbnailTableHash.IsZero())
			|| (BulkDataSize == 0) != BulkDataHash.IsZero())
			return {E::InvalidFormatHeader, "Summary", R::DeclaredExtent};
		return {};
	}

	auto FPackageFileSummary::VerifyHeader(FByteView Header) const -> bool
	{
		return ImportOffset >= SerializedSize && Header.size() == ImportOffset
			&& HashSections(Header.first(HashOffset), Header.subspan(SerializedSize)) == HeaderHash;
	}

	auto FPackageFileSummary::VerifySavedHash(FByteView Main) const -> bool
	{
		return Main.size() == FileSize && Main.size() >= SerializedSize
			&& HashSections(Main.first(SavedOffset), Main.subspan(SerializedSize)) == SavedHash;
	}

	auto FPackageFileSummary::VerifyDirectory(FByteView Main) const -> bool
	{
		return Main.size() >= ValuesOffset && ValidLayout(*this)
			&& FXxHash128::HashBuffer(Main.subspan(ImportOffset, ValuesOffset - ImportOffset)) == DirectoryHash;
	}

	auto FPackageFileSummary::VerifyThumbnailTable(FByteView Table) const -> bool
	{
		return ThumbnailTableOffset && ThumbnailImagesOffset > ThumbnailTableOffset
			&& Table.size() == ThumbnailImagesOffset - ThumbnailTableOffset
			&& FXxHash128::HashBuffer(Table) == ThumbnailTableHash;
	}
}
