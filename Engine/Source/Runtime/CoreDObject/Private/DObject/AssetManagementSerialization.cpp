#include "DObject/AssetManagementSerialization.h"

#include "DObject/AssetBundleData.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	static constexpr uint32 MaxAssetMetadataEntries = 65536;

	auto WriteAssetRegistryTags(FMemoryWriter& Writer, const FAssetDataTagMap& Tags) -> bool
	{
		if (Tags.size() > MaxAssetMetadataEntries) return false;
		std::vector<std::pair<std::string, const std::string*>> Sorted;
		Sorted.reserve(Tags.size());
		for (const auto& [Name, Value] : Tags)
		{
			if (Name.IsNone() || Value.empty()) return false;
			auto Key = Name.ToString();
			if (Key.size() >= FName::MaxSize || FName(Key) != Name) return false;
			Sorted.emplace_back(std::move(Key), &Value);
		}
		std::ranges::sort(Sorted, {}, &decltype(Sorted)::value_type::first);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Sorted.size()));
		for (const auto& [Key, Value] : Sorted)
		{
			Writer.WriteString(Key);
			Writer.WriteString(*Value);
		}
		return !Writer.IsError();
	}

	auto ReadAssetRegistryTags(FMemoryReader& Reader, FAssetDataTagMap& Tags) -> bool
	{
		uint32 Count = 0;
		if (!Reader.ReadInteger<uint32>(Count) || Count > MaxAssetMetadataEntries) return false;
		Tags.clear();
		std::string Previous;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			std::string Key, Value;
			if (!Reader.ReadString(Key, FName::MaxSize - 1) || Key <= Previous
				|| !Reader.ReadString(Value) || Value.empty()) return false;
			const FName Name(Key);
			if (Name.IsNone() || Name.ToString() != Key || !Tags.emplace(Name, std::move(Value)).second) return false;
			Previous = std::move(Key);
		}
		return true;
	}

	auto WriteAssetManagementMetadata(FMemoryWriter& Writer, const FPrimaryAssetId& Id,
		const FAssetBundleData& Data) -> bool
	{
		const auto Text = Id.ToString();
		if (Text.find(':') != Text.rfind(':') || Data.Bundles.size() > MaxAssetMetadataEntries) return false;
		Writer.WriteString(Text);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Data.Bundles.size()));
		for (const auto& Entry : Data.Bundles)
		{
			if (Entry.BundleAssets.size() > MaxAssetMetadataEntries) return false;
			Writer.WriteString(Entry.BundleName.ToString());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry.BundleAssets.size()));
			for (const auto& Path : Entry.BundleAssets) Writer.WriteString(Path.ToString());
		}
		return !Writer.IsError();
	}
	auto ReadAssetManagementMetadata(FMemoryReader& Reader, FPrimaryAssetId& Id,
		FAssetBundleData& Data) -> bool
	{
		FPrimaryAssetId ParsedId;
		FAssetBundleData ParsedData;
		uint32 Count = 0;
		std::string Text;
		if (!Reader.ReadString(Text)
			|| (!Text.empty() && !FPrimaryAssetId::TryParse(Text, ParsedId))
			|| !Reader.ReadInteger<uint32>(Count) || Count > MaxAssetMetadataEntries) return false;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			uint32 Paths = 0;
			if (!Reader.ReadString(Text) || Text.empty() || !Reader.ReadInteger<uint32>(Paths) || Paths > MaxAssetMetadataEntries) return false;
			FAssetBundleEntry Entry{FName(Text), {}};
			for (uint32 PathIndex = 0; PathIndex < Paths; ++PathIndex)
			{
				FTopLevelAssetPath Path;
				if (!Reader.ReadString(Text) || !FTopLevelAssetPath::TryCreateSerializedReference(Text, Path)) return false;
				Entry.BundleAssets.push_back(Path);
			}
			ParsedData.Bundles.push_back(std::move(Entry));
		}
		if (!ParsedData.IsValid()) return false;
		Id = ParsedId; Data = std::move(ParsedData);
		return true;
	}
}
