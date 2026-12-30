#include "CookOutputInternal.h"
#include "Serialization/MemoryArchive.h"
namespace Durin
{
	using namespace AssetPrivate;
	namespace
	{
		auto AppendString(FMemoryWriter& Writer, std::string_view Value) -> bool
		{
			if (Value.empty() || Value.find('\0') != std::string_view::npos || Value.size() > 4096
				|| Value.size() > std::numeric_limits<uint32>::max()) return false;
			Writer.WriteInteger<uint32>(static_cast<uint32>(Value.size()));
			Writer.WriteBytes(std::as_bytes(std::span(Value)));
			return !Writer.IsError();
		}

		auto ValidProjection(const FCookInputProjection& Input) -> bool
		{
			const auto& Source = Input.Source;
			if (Source.Exports.size() > MaximumCookDependencyRecords || Source.References.size() > MaximumCookDependencyRecords
				|| Source.BuildPackages.size() > MaximumCookDependencyRecords)
				return false;
			std::unordered_set<std::string_view> Paths;
			for (const auto& Export : Source.Exports)
				if (Export.Path.empty() || !Paths.insert(Export.Path).second) return false;
			for (const auto& Edge : Source.References)
				if (Edge.SourceObjectId == 0 || Edge.SourceObjectId > Source.Exports.size()
					|| !Edge.TargetPath.IsValid() || Edge.Kind > EAssetReferenceKind::Redirect) return false;
			for (const auto& Record : Input.Records)
			{
				if (Record.Kind == ECookBuildDependencyKind::ExternalFile)
				{
					if (Record.Value.empty() || std::ranges::contains(Record.Value, std::byte{})) return false;
				}
				else if ((Record.Kind != ECookBuildDependencyKind::DirectPackage
					&& Record.Kind != ECookBuildDependencyKind::TransitivePackage) || !Record.Value.empty()) return false;
			}
			return true;
		}

		auto WriteSource(FMemoryWriter& Writer, const FCookSource& Source) -> void
		{
			Writer.WriteInteger<uint32>(static_cast<uint32>(Source.Exports.size()));
			for (const auto& Export : Source.Exports)
			{
				Writer.WriteString(Export.Path);
				Writer.WriteInteger<uint8>((Export.bTopLevel ? 1 : 0) | (Export.bIncluded ? 2 : 0));
			}
			Writer.WriteInteger<uint32>(static_cast<uint32>(Source.BuildPackages.size()));
			for (const auto& Path : Source.BuildPackages) Writer.WriteString(Path.GetView());
			Writer.WriteInteger<uint32>(static_cast<uint32>(Source.References.size()));
			for (const auto& Edge : Source.References)
			{
				Writer.WriteInteger<uint32>(Edge.SourceObjectId);
				Writer.WriteInteger(static_cast<uint8>(Edge.Kind));
				Writer.WriteInteger<uint8>(Edge.bEditorOnly);
				Writer.WriteString(Edge.TargetPath.ToString());
				Writer.WriteString(Edge.ExpectedClass);
				Writer.WriteString(Edge.FieldName);
				Writer.WriteString(Edge.DisplayRoute);
			}
		}

		class FStateReader
		{
		public:
			explicit FStateReader(FByteView InBytes)
				: Reader(InBytes, {MaximumCookStateBytes, MaximumCookDependencyBytes})
			{
			}

			template<typename TValue>
			auto Read(TValue& OutValue) -> bool
			{
				return Reader.ReadInteger(OutValue);
			}

			auto ReadString(std::string& OutValue) -> bool
			{
				uint32 Size = 0;
				if (!Read(Size) || Size == 0 || Size > 4096
					|| Size > Reader.GetRemainingPayloadBytes()) return false;
				FByteView Encoded;
				if (!Reader.ReadRegion(Size, Encoded, 4096)) return false;
				OutValue.assign(reinterpret_cast<const char*>(Encoded.data()), Encoded.size());
				return OutValue.find('\0') == std::string::npos;
			}

			auto ReadSource(FCookSource& Source) -> bool
			{
				uint32 Count;
				uint8 Flags;
				if (!Read(Count) || Count > MaximumCookDependencyRecords) return false;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					auto& Export = Source.Exports.emplace_back();
					if (!Reader.ReadString(Export.Path) || !Read(Flags) || Flags > 3) return false;
					Export.bTopLevel = (Flags & 1) != 0;
					Export.bIncluded = (Flags & 2) != 0;
				}
				std::string Path;
				if (!Read(Count) || Count > MaximumCookDependencyRecords) return false;
				for (uint32 Index = 0; Index < Count; ++Index)
					if (!Reader.ReadString(Path) || !FPackagePath::TryCreateSerializedReference(Path, Source.BuildPackages.emplace_back())) return false;
				if (!Read(Count) || Count > MaximumCookDependencyRecords) return false;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					auto& Edge = Source.References.emplace_back();
					uint8 Kind;
					if (!Read(Edge.SourceObjectId) || !Read(Kind) || !Read(Flags) || Flags > 1
						|| !Reader.ReadString(Path) || !FSoftObjectPath::TryCreateSerializedReference(Path, Edge.TargetPath)
						|| !Reader.ReadString(Edge.ExpectedClass) || !Reader.ReadString(Edge.FieldName)
						|| !Reader.ReadString(Edge.DisplayRoute)) return false;
					Edge.Kind = static_cast<EAssetReferenceKind>(Kind);
					Edge.bEditorOnly = Flags != 0;
				}
				return true;
			}

			auto ReadDependencies(std::vector<FCookBuildDependency>& Out) -> FCookStateResult
			{
				uint32 Size = 0;
				FByteView Bytes;
				if (!Read(Size) || Size > MaximumCookDependencyBytes
					|| !Reader.ReadRegion(Size, Bytes, MaximumCookDependencyBytes))
					return {.Error = ECookStateError::DependencyFrame, .Actual = Size,
						.Maximum = MaximumCookDependencyBytes, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
				if (const auto Decoded = DecodeCookBuildDependencies(Bytes, Out); !Decoded)
					return {.Error = ECookStateError::Dependency, .DependencyCause = Decoded};
				return {};
			}

			auto GetRemainingPayloadBytes() const -> uint64 { return Reader.GetRemainingPayloadBytes(); }

			auto IsAtEnd() const -> bool { return Reader.IsAtEnd(); }

		private:
			FMemoryReader Reader;
		};

	}

	auto FormatCookStateError(const FCookStateResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookStateError::None: return {};
		case ECookStateError::Header: return "Cook state header is unsupported or corrupt.";
		case ECookStateError::DuplicatePath: return "Cook state contains a duplicate package path: " + Result.VirtualPath;
		case ECookStateError::String: return "Cook state string is invalid or exceeds its bound: " + Result.VirtualPath;
		case ECookStateError::ByteLimit: return "Cook state exceeds its byte bound.";
		case ECookStateError::Entry: return "Cook state entry is corrupt or noncanonical: " + Result.VirtualPath;
		case ECookStateError::DependencyFrame: return "Cook state dependency frame is truncated or oversized.";
		case ECookStateError::Dependency: return Result.DependencyCause ? FormatCookDependencyCodecError(*Result.DependencyCause) : "Cook state dependency is invalid.";
		case ECookStateError::TrailingBytes: return "Cook state has trailing bytes.";
		}
		return {};
	}

	auto EncodeCookState(const FCookState& State, FXxHash128 ManifestDigest, FByteBuffer& OutBytes) -> FCookStateResult
	{
		OutBytes.clear();
		if ((State.TargetPlatform != ECookTargetPlatform::Win64
				&& State.TargetPlatform != ECookTargetPlatform::MacOS)
			|| (State.TargetProfile != ECookTargetProfile::Game
				&& State.TargetProfile != ECookTargetProfile::EditorValidation)
			|| State.Entries.size() > MaximumCookStateEntries)
			return {.Error = ECookStateError::Header, .Actual = State.Entries.size(), .Maximum = MaximumCookStateEntries, .TargetPlatform = State.TargetPlatform, .TargetProfile = State.TargetProfile};
		std::vector<const FCookStateEntry*> Entries;
		Entries.reserve(State.Entries.size());
		for (const FCookStateEntry& Entry : State.Entries)
			Entries.push_back(&Entry);
		std::ranges::sort(Entries, {}, &FCookStateEntry::VirtualPackagePath);
		for (size_t Index = 1; Index < Entries.size(); ++Index)
			if (Entries[Index - 1]->VirtualPackagePath == Entries[Index]->VirtualPackagePath)
				return {.Error = ECookStateError::DuplicatePath, .VirtualPath = Entries[Index]->VirtualPackagePath, .EntryIndex = Index};
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage, {MaximumCookStateBytes, MaximumCookDependencyBytes});
		Writer.WriteInteger<uint32>(CookStateMagic);
		Writer.WriteInteger<uint32>(CookStateVersion);
		Writer.WriteInteger(static_cast<uint32>(State.TargetPlatform));
		Writer.WriteInteger(static_cast<uint32>(State.TargetProfile));
		Writer.WriteInteger<uint32>(static_cast<uint32>(Entries.size()));
		Writer.WriteInteger<uint32>(0);
		Writer.WriteHash128(ManifestDigest);
		for (const FCookStateEntry* Entry : Entries)
		{
			if (!AppendString(Writer, Entry->VirtualPackagePath)
				|| !AppendString(Writer, Entry->Serializer))
				return {.Error = ECookStateError::String, .VirtualPath = Entry->VirtualPackagePath, .Maximum = 4096};
			Writer.WriteHash128(Entry->InputFingerprint);
			Writer.WriteInteger<uint32>(Entry->SerializerVersion);
			if (Entry->MaterialShaderHashes.size() > 65536
				|| !std::ranges::is_sorted(Entry->MaterialShaderHashes, std::less<FXxHash128>{})
				|| std::ranges::adjacent_find(Entry->MaterialShaderHashes) != Entry->MaterialShaderHashes.end()
				|| std::ranges::any_of(Entry->MaterialShaderHashes, &FXxHash128::IsZero))
				return {.Error = ECookStateError::Entry, .VirtualPath = Entry->VirtualPackagePath};
			Writer.WriteInteger<uint32>(static_cast<uint32>(Entry->MaterialShaderHashes.size()));
			for (const auto& Hash : Entry->MaterialShaderHashes) Writer.WriteHash128(Hash);
			FByteBuffer Dependencies;
			if (const auto Encoded = EncodeCookBuildDependencies(Entry->BuildDependencies, Dependencies); !Encoded)
				return {.Error = ECookStateError::Dependency, .VirtualPath = Entry->VirtualPackagePath, .DependencyCause = Encoded};
			Writer.WriteInteger<uint32>(static_cast<uint32>(Dependencies.size()));
			Writer.WriteBytes(Dependencies);
		}
		if (State.Inputs.size() > MaximumCookDependencyRecords)
			return {.Error = ECookStateError::Header, .Actual = State.Inputs.size(), .Maximum = MaximumCookDependencyRecords};
		std::vector<const FCookInputProjection*> Inputs;
		for (const auto& Input : State.Inputs) Inputs.push_back(&Input);
		std::ranges::sort(Inputs, {}, &FCookInputProjection::VirtualPackagePath);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Inputs.size()));
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
		{
			const auto& Input = *Inputs[Index];
			if (!ValidProjection(Input)) return {.Error = ECookStateError::Entry, .VirtualPath = Input.VirtualPackagePath};
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Input.VirtualPackagePath, Path)
				|| (Index && Inputs[Index - 1]->VirtualPackagePath == Input.VirtualPackagePath))
				return {.Error = ECookStateError::Entry, .VirtualPath = Input.VirtualPackagePath};
			if (!AppendString(Writer, Input.VirtualPackagePath)) return {.Error = ECookStateError::String, .VirtualPath = Input.VirtualPackagePath};
			Writer.WriteHash128(Input.Digest.Source);
			Writer.WriteHash128(Input.Digest.Bulk);
			Writer.WriteHash128(Input.Digest.Schema);
			WriteSource(Writer, Input.Source);
			FByteBuffer Records;
			if (auto Encoded = EncodeCookBuildDependencies(Input.Records, Records); !Encoded)
				return {.Error = ECookStateError::Dependency, .VirtualPath = Input.VirtualPackagePath, .DependencyCause = Encoded};
			Writer.WriteInteger<uint32>(static_cast<uint32>(Records.size()));
			Writer.WriteBytes(Records);
		}
		Writer.WriteHash128(FXxHash128::HashBuffer(WriterStorage));
		if (Writer.IsError())
			return {.Error = ECookStateError::ByteLimit, .Maximum = MaximumCookStateBytes};
		OutBytes = std::move(WriterStorage);
		return {};
	}

	auto DecodeCookState(FByteView Bytes, FXxHash128 ManifestDigest, FCookState& OutState) -> FCookStateResult
	{
		OutState = {};
		if (Bytes.size() > MaximumCookStateBytes)
			return {.Error = ECookStateError::ByteLimit, .Actual = Bytes.size(), .Maximum = MaximumCookStateBytes};
		FStateReader Reader(Bytes);
		FXxHash128 RecordedDigest;
		uint32 Magic = 0, Version = 0, Platform = 0, Profile = 0, Count = 0, Reserved = 0;
		if (!Reader.Read(Magic) || !Reader.Read(Version) || !Reader.Read(Platform)
			|| !Reader.Read(Profile) || !Reader.Read(Count) || !Reader.Read(Reserved)
			|| Magic != CookStateMagic || Version != CookStateVersion || Reserved != 0
			|| !Reader.Read(RecordedDigest.HashLow) || !Reader.Read(RecordedDigest.HashHigh) || RecordedDigest != ManifestDigest
			|| Count > MaximumCookStateEntries || Count > Reader.GetRemainingPayloadBytes() / 42
			|| (Platform != static_cast<uint32>(ECookTargetPlatform::Win64)
				&& Platform != static_cast<uint32>(ECookTargetPlatform::MacOS))
			|| (Profile != static_cast<uint32>(ECookTargetProfile::Game)
				&& Profile != static_cast<uint32>(ECookTargetProfile::EditorValidation)))
			return {.Error = ECookStateError::Header, .Actual = Count, .Maximum = MaximumCookStateEntries, .RemainingBytes = Reader.GetRemainingPayloadBytes(), .Version = Version, .TargetPlatform = static_cast<ECookTargetPlatform>(Platform), .TargetProfile = static_cast<ECookTargetProfile>(Profile)};
		FCookState Candidate{
			static_cast<ECookTargetPlatform>(Platform),
			static_cast<ECookTargetProfile>(Profile)
		};
		Candidate.Entries.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			FCookStateEntry Entry;
			if (!Reader.ReadString(Entry.VirtualPackagePath)
				|| !Reader.ReadString(Entry.Serializer)
				|| !Reader.Read(Entry.InputFingerprint.HashLow)
				|| !Reader.Read(Entry.InputFingerprint.HashHigh)
				|| !Reader.Read(Entry.SerializerVersion))
				return {.Error = ECookStateError::Entry, .VirtualPath = Entry.VirtualPackagePath, .EntryIndex = Index, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
			uint32 CodeCount{};
			if (!Reader.Read(CodeCount) || CodeCount > 65536 || CodeCount > Reader.GetRemainingPayloadBytes() / 16)
				return {.Error = ECookStateError::Entry, .VirtualPath = Entry.VirtualPackagePath};
			for (uint32 I = 0; I < CodeCount; ++I)
			{
				FXxHash128 Hash;
				if (!Reader.Read(Hash.HashLow) || !Reader.Read(Hash.HashHigh) || Hash.IsZero()
					|| (!Entry.MaterialShaderHashes.empty() && !(Entry.MaterialShaderHashes.back() < Hash)))
					return {.Error = ECookStateError::Entry, .VirtualPath = Entry.VirtualPackagePath};
				Entry.MaterialShaderHashes.push_back(Hash);
			}
			if (auto Dependencies = Reader.ReadDependencies(Entry.BuildDependencies); !Dependencies)
			{
				Dependencies.VirtualPath = Entry.VirtualPackagePath;
				Dependencies.EntryIndex = Index;
				return Dependencies;
			}
			if (Index && !(Candidate.Entries.back().VirtualPackagePath < Entry.VirtualPackagePath))
				return {.Error = ECookStateError::Entry, .VirtualPath = Entry.VirtualPackagePath, .EntryIndex = Index, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
			Candidate.Entries.push_back(std::move(Entry));
		}
		uint32 InputCount = 0;
		if (!Reader.Read(InputCount) || InputCount > MaximumCookDependencyRecords
			|| InputCount > Reader.GetRemainingPayloadBytes() / 57)
			return {.Error = ECookStateError::Entry, .Actual = InputCount, .Maximum = MaximumCookDependencyRecords};
		for (uint32 Index = 0; Index < InputCount; ++Index)
		{
			FCookInputProjection Input;
			if (!Reader.ReadString(Input.VirtualPackagePath)
				|| !Reader.Read(Input.Digest.Source.HashLow) || !Reader.Read(Input.Digest.Source.HashHigh)
				|| !Reader.Read(Input.Digest.Bulk.HashLow) || !Reader.Read(Input.Digest.Bulk.HashHigh)
				|| !Reader.Read(Input.Digest.Schema.HashLow) || !Reader.Read(Input.Digest.Schema.HashHigh)
				|| !Reader.ReadSource(Input.Source))
				return {.Error = ECookStateError::Entry, .EntryIndex = Index};
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Input.VirtualPackagePath, Path)
				|| (Index && !(Candidate.Inputs.back().VirtualPackagePath < Input.VirtualPackagePath)))
				return {.Error = ECookStateError::Entry, .VirtualPath = Input.VirtualPackagePath, .EntryIndex = Index};
			if (auto Decoded = Reader.ReadDependencies(Input.Records); !Decoded) return Decoded;
			if (!ValidProjection(Input)) return {.Error = ECookStateError::Entry, .VirtualPath = Input.VirtualPackagePath};
			Candidate.Inputs.push_back(std::move(Input));
		}
		FXxHash128 Checksum;
		if (!Reader.Read(Checksum.HashLow) || !Reader.Read(Checksum.HashHigh)
			|| Checksum != FXxHash128::HashBuffer(Bytes.first(Bytes.size() - 16))) return {.Error = ECookStateError::Header};
		if (!Reader.IsAtEnd()) return {.Error = ECookStateError::TrailingBytes, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
		OutState = std::move(Candidate);
		return {};
	}

}
