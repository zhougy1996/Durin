#include "CacheRecordStorage.h"
#include "DerivedDataCacheRecordPrivate.h"
#include "Misc/StringConvert.h"
#include "Serialization/BinaryEncoding.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
namespace Durin::DerivedData::Private
{
	namespace
	{
		auto HashBytes(FXxHash128 Hash) -> std::array<std::byte, 16>
		{
			std::array<std::byte, 16> Bytes;
			std::ranges::copy(EncodeBinaryInteger(Hash.HashLow), Bytes.begin());
			std::ranges::copy(EncodeBinaryInteger(Hash.HashHigh), Bytes.begin() + 8);
			return Bytes;
		}
		auto ReadHash(FCbFieldView Field) -> FXxHash128
		{
			const auto Bytes = Field.AsBinaryView();
			if (Bytes.size() != 16) return {};
			FMemoryReader R(Bytes);
			FXxHash128 Hash;
			if (!R.ReadHash128(Hash)) return {};
			return Hash;
		}
		auto ReadAttachmentHash(FCbObjectView Attachment) -> FXxHash128
		{
			static constexpr std::string_view AttachmentNames[]{"Hash", "Version", "Algorithm", "Namespace"};
			auto [Hash, Version, Algorithm, Namespace] = ReadRecordFields(Attachment, AttachmentNames);
			if (Version.AsUInt32() != FCacheBlobIdentity::Version || Algorithm.AsString() != FCacheBlobIdentity::Algorithm
				|| Namespace.AsString() != FCacheBlobIdentity::Namespace) return {};
			return ReadHash(Hash);
		}
	} // namespace
	auto EncodeCacheManifest(const FCacheRecord& Record) -> std::expected<FSharedByteBuffer, FCacheError>
	try
	{
		if (!Record.IsValid()) return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cannot encode an empty record."});
		const auto Bucket = Record.GetKey().GetBucket().ToString();
		if (!StringUtils::IsValidUtf8WithoutNulls(Bucket))
			return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cache bucket is not valid UTF-8."});
		FCbWriter Root;
		Root.AddString(Bucket, "Bucket");
		Root.AddBinary(HashBytes(Record.GetKey().GetHash()), "Key");
		Root.AddObject(Record.GetMeta().GetView(), "Meta");
		Root.BeginArray("Values");
		for (const auto& Item : Record.GetValues())
		{
			const auto Identity = BlobIdentity(Item.Value);
			Root.BeginObject();
			Root.BeginObject("Attachment");
			Root.AddString(Identity.Algorithm, "Algorithm");
			Root.AddBinary(HashBytes(Identity.Hash), "Hash");
			Root.AddString(Identity.Namespace, "Namespace");
			Root.AddUInt64(Identity.Version, "Version");
			Root.EndObject();
			Root.AddObjectId({Item.Id.GetBytes()}, "Id");
			Root.AddUInt64(Item.Value.GetRawSize(), "RawSize");
			Root.EndObject();
		}
		Root.EndArray();
		const auto Body = Root.SaveObject().GetBytes();
		FByteBuffer WStorage;
		FMemoryWriter W(WStorage, {.MaximumTotalBytes = MaximumManifestFileBytes});
		W.Reserve(Body.GetSize() + 32);
		WriteBinaryHeader(W, {0x4d424444, 3, 0});
		W.WriteBytes(Body.GetBytes());
		W.WriteHash128(FXxHash128::HashBuffer(WStorage));
		if (W.IsError()) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Manifest exceeds the file size limit."});
		return FSharedByteBuffer::Take(std::move(WStorage));
	}
	catch (const std::bad_alloc&)
	{
		return std::unexpected(FCacheError{ECacheError::StorageFailure, "Manifest allocation failed."});
	}
	auto DecodeCacheManifest(const FCacheKey& ExpectedKey, FSharedByteBuffer Bytes) -> std::expected<FCacheRecord, FCacheError>
	try
	{
		auto Corrupt = [] { return std::unexpected(FCacheError{ECacheError::Corrupt, "Cache manifest is malformed or unsupported."}); };
		if (!ExpectedKey.IsValid() || Bytes.GetSize() < 49 || Bytes.GetSize() > MaximumManifestFileBytes) return Corrupt();
		const uint64 BodySize = Bytes.GetSize() - 16;
		FMemoryReader Trailer(Bytes.GetBytes().last(16));
		FXxHash128 Hash;
		if (!Trailer.ReadHash128(Hash) || Hash != FXxHash128::HashBuffer(Bytes.GetBytes().first(BodySize))) return Corrupt();
		FMemoryReader Header(Bytes.GetBytes().first(16));
		if (!ReadAndValidateBinaryHeader(Header, 0x4d424444, 3, 0)) return Corrupt();
		auto Object = FCbObject::TryLoad(Bytes.MakeView(16, BodySize - 16), ManifestReadLimits);
		if (!Object) return Corrupt();
		static constexpr std::string_view RootNames[]{"Bucket", "Key", "Meta", "Values"};
		auto [Bucket, Key, Meta, ValuesField] = ReadRecordFields(Object->GetView(), RootNames);
		const auto Values = ValuesField.AsArrayView();
		if (Bucket.AsString() != ExpectedKey.GetBucket().ToString() || ReadHash(Key) != ExpectedKey.GetHash()
			|| !Values.IsValid()) return Corrupt();
		FCacheRecordBuilder Builder(ExpectedKey);
		if (!Builder.SetMeta(FCbField::MakeView(Meta, Object->GetBytes()).AsObject())) return Corrupt();
		FValueId Previous;
		for (auto Value : Values)
		{
			static constexpr std::string_view ValueNames[]{"Id", "RawSize", "Attachment"};
			auto [Id, SizeField, Attachment] = ReadRecordFields(Value.AsObjectView(), ValueNames);
			const auto ValueId = FValueId::FromBytes(Id.AsObjectId().Bytes);
			const auto RawHash = ReadAttachmentHash(Attachment.AsObjectView());
			const auto Size = SizeField.AsUInt64();
			if (SizeField.HasError() || (!Previous.IsNull() && Previous >= ValueId)) return Corrupt();
			if (!Builder.AddValue(ValueId, FValue::FromReference(RawHash, Size))) return Corrupt();
			Previous = ValueId;
		}
		auto Record = std::move(Builder).Build();
		if (!Record) return Corrupt();
		return std::move(*Record);
	}
	catch (const std::bad_alloc&)
	{
		return std::unexpected(FCacheError{ECacheError::StorageFailure, "Manifest allocation failed."});
	}
} // namespace Durin::DerivedData::Private
