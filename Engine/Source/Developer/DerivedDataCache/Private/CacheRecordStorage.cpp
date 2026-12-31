#include "CacheRecordStorage.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
namespace Durin::DerivedData::Private
{
	namespace
	{
		auto HashBytes(FXxHash128 Hash) -> FSharedByteBuffer
		{
			FByteBuffer WBuffer;
			FMemoryWriter W(WBuffer);
			W.WriteHash128(Hash);
			return FSharedByteBuffer::Take(std::move(WBuffer));
		}
		auto ReadHash(FCbFieldView Field) -> std::optional<FXxHash128>
		{
			const auto Bytes = Field.AsBinary();
			if (!Bytes || Bytes->GetSize() != 16) return {};
			FMemoryReader R(Bytes->GetBytes());
			FXxHash128 Hash;
			if (!R.ReadHash128(Hash)) return {};
			return Hash;
		}
	} // namespace
	auto EncodeCacheManifest(const FCacheRecord& Record) -> std::expected<FSharedByteBuffer, FCacheError>
	try
	{
		auto TooLarge = [] { return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Manifest exceeds encoded size or compact binary limits."}); };
		if (!Record.IsValid()) return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cannot encode an empty record."});
		FCbWriter Root(RecordCbLimits), Values(RecordCbLimits);
		Root.AddString(std::string(Record.GetKey().GetBucket().ToString()), "Bucket");
		Root.AddBinary(HashBytes(Record.GetKey().GetHash()), "Key");
		Root.AddObject(Record.GetMeta(), "Meta");
		for (const auto& Item : Record.GetValues())
		{
			const auto Identity = BlobIdentity(Item.Value);
			FCbWriter Attachment(RecordCbLimits), Value(RecordCbLimits);
			Attachment.AddUInt64(Identity.Version, "Version");
			Attachment.AddString(std::string(Identity.Algorithm), "Algorithm");
			Attachment.AddString(std::string(Identity.Namespace), "Namespace");
			Attachment.AddBinary(HashBytes(Identity.Hash), "Hash");
			auto Ref = Attachment.SaveObject();
			if (!Ref) return TooLarge();
			Value.AddObjectId({Item.Id.GetBytes()}, "Id");
			Value.AddUInt64(Item.Value.GetRawSize(), "RawSize");
			Value.AddObject(std::move(*Ref), "Attachment");
			auto Object = Value.SaveObject();
			if (!Object || !Values.AddObject(std::move(*Object))) return TooLarge();
		}
		auto ValueArray = Values.SaveArray();
		if (!ValueArray || !Root.AddArray(std::move(*ValueArray), "Values")) return TooLarge();
		auto Object = Root.SaveObject();
		if (!Object) return TooLarge();
		FByteBuffer WStorage;
		FMemoryWriter W(WStorage, {.MaximumTotalBytes = MaximumManifestFileBytes});
		W.Reserve(Object->GetBytes().GetSize() + 32);
		WriteBinaryHeader(W, {0x4d424444, 3, 0});
		W.WriteBytes(Object->GetBytes().GetBytes());
		W.WriteHash128(FXxHash128::HashBuffer(WStorage));
		if (W.IsError()) return TooLarge();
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
		FMemoryReader Trailer(Bytes.MakeView(BodySize, 16).GetBytes());
		FXxHash128 Hash;
		if (!Trailer.ReadHash128(Hash) || Hash != FXxHash128::HashBuffer(Bytes.MakeView(0, BodySize).GetBytes())) return Corrupt();
		FMemoryReader Header(Bytes.MakeView(0, 16).GetBytes());
		if (!ReadAndValidateBinaryHeader(Header, 0x4d424444, 3, 0)) return Corrupt();
		auto Object = FCbObject::TryLoad(Bytes.MakeView(16, BodySize - 16), RecordCbLimits);
		if (!Object) return Corrupt();
		const auto Root = Object->GetView();
		const auto Bucket = Root.Find("Bucket").AsString();
		const auto Key = ReadHash(Root.Find("Key"));
		const auto Values = Root.Find("Values").AsArray();
		const auto Meta = Root.Find("Meta");
		if (Root.Num() != 4 || !Bucket || *Bucket != ExpectedKey.GetBucket().ToString() || !Key || *Key != ExpectedKey.GetHash()
			|| !Meta.AsObject().IsValid() || !Values.IsValid()) return Corrupt();
		auto LoadedMeta = FCbObject::TryLoad(Meta.GetBytes(), RecordCbLimits);
		if (!LoadedMeta) return Corrupt();
		FCacheRecordBuilder Builder(ExpectedKey);
		if (!Builder.SetMeta(std::move(*LoadedMeta))) return Corrupt();
		FValueId Previous;
		for (const auto& Field : Values.GetFields())
		{
			const auto Value = Field.AsObject();
			const auto Id = Value.Find("Id").AsObjectId();
			const auto Size = Value.Find("RawSize").AsUInt64();
			const auto Attachment = Value.Find("Attachment").AsObject();
			const auto RawHash = ReadHash(Attachment.Find("Hash"));
			if (Value.Num() != 3 || !Id || !Size || Attachment.Num() != 4 || !RawHash
				|| Attachment.Find("Version").AsUInt64() != FCacheBlobIdentity::Version || Attachment.Find("Algorithm").AsString() != FCacheBlobIdentity::Algorithm
				|| Attachment.Find("Namespace").AsString() != FCacheBlobIdentity::Namespace) return Corrupt();
			const auto ValueId = FValueId::FromBytes(Id->Bytes);
			if (ValueId.IsNull() || (!Previous.IsNull() && Previous >= ValueId)) return Corrupt();
			if (!Builder.AddValue(ValueId, FValue::FromReference(*RawHash, *Size))) return Corrupt();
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
