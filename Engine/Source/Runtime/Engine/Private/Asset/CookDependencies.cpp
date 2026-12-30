#include "Asset/CookDependencies.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	namespace
	{
		auto Identity(const FCookBuildDependency& Record)
		{
			return std::tuple(Record.Kind, std::string_view(Record.LogicalName));
		}

		auto Valid(const FCookBuildDependency& Record) -> bool
		{
			return Record.Kind >= ECookBuildDependencyKind::SourcePackage
				&& Record.Kind <= ECookBuildDependencyKind::SchemaProducerVersion
				&& !Record.LogicalName.empty() && Record.LogicalName.size() <= 4096
				&& Record.LogicalName.find('\0') == std::string::npos
				&& Record.Value.size() <= MaximumCookDependencyValueBytes;
		}
	}

	auto FormatCookDependencyCodecError(const FCookDependencyCodecResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookDependencyCodecError::None: return {};
		case ECookDependencyCodecError::RecordLimit: return "Cook dependency record limit exceeded.";
		case ECookDependencyCodecError::InvalidRecord: return "Invalid Cook dependency kind, name or value: " + Result.LogicalName;
		case ECookDependencyCodecError::Duplicate: return "Duplicate Cook dependency identity: " + Result.LogicalName;
		case ECookDependencyCodecError::ByteLimit: return "Cook dependency byte limit exceeded.";
		case ECookDependencyCodecError::Header: return "Invalid Cook dependency header.";
		case ECookDependencyCodecError::TruncatedRecord: return "Truncated or oversized Cook dependency.";
		case ECookDependencyCodecError::Noncanonical: return "Invalid, duplicate or unsorted Cook dependency: " + Result.LogicalName;
		case ECookDependencyCodecError::TrailingBytes: return "Trailing Cook dependency bytes.";
		}
		return {};
	}

	static auto VisitCanonicalDependencies(std::span<const FCookBuildDependency> Records,
		auto&& Visit) -> FCookDependencyCodecResult
	{
		if (Records.size() > MaximumCookDependencyRecords)
			return {.Error = ECookDependencyCodecError::RecordLimit, .Actual = Records.size(), .Maximum = MaximumCookDependencyRecords};
		std::vector<const FCookBuildDependency*> Sorted;
		if (!std::ranges::is_sorted(Records, {}, Identity))
		{
			Sorted.reserve(Records.size());
			for (const auto& Record : Records) Sorted.push_back(&Record);
			std::ranges::sort(Sorted, [](const auto* A, const auto* B) { return Identity(*A) < Identity(*B); });
		}
		uint64 Bytes = 8; // Version and record count.
		const FCookBuildDependency* Previous = nullptr;
		for (size_t Index = 0; Index < Records.size(); ++Index)
		{
			const auto& Record = Sorted.empty() ? Records[Index] : *Sorted[Index];
			if (!Valid(Record)) return {.Error = ECookDependencyCodecError::InvalidRecord, .Kind = Record.Kind, .LogicalName = Record.LogicalName, .Actual = Record.Value.size(), .Maximum = MaximumCookDependencyValueBytes};
			if (Previous && Identity(*Previous) == Identity(Record))
				return {.Error = ECookDependencyCodecError::Duplicate, .Kind = Record.Kind, .LogicalName = Record.LogicalName, .RecordIndex = Index};
			Previous = &Record;
			Bytes += 9 + Record.LogicalName.size() + Record.Value.size();
			if (Bytes > MaximumCookDependencyBytes)
				return {.Error = ECookDependencyCodecError::ByteLimit, .Maximum = MaximumCookDependencyBytes};
			Visit(Record, Bytes);
		}
		return {};
	}

	auto EncodeCookBuildDependencies(std::span<const FCookBuildDependency> Records,
		FByteBuffer& OutBytes) -> FCookDependencyCodecResult
	{
		OutBytes.clear();
		FByteBuffer WriterBuffer;
		FMemoryWriter Writer(WriterBuffer, {MaximumCookDependencyBytes, MaximumCookDependencyValueBytes});
		Writer.WriteInteger<uint32>(1); // Canonical dependency encoding version.
		Writer.WriteInteger<uint32>(static_cast<uint32>(Records.size()));
		const auto Result = VisitCanonicalDependencies(Records, [&](const FCookBuildDependency& Record, uint64) {
			Writer.WriteInteger(static_cast<uint8>(Record.Kind));
			Writer.WriteInteger<uint32>(static_cast<uint32>(Record.LogicalName.size()));
			Writer.WriteBytes(std::as_bytes(std::span(Record.LogicalName)));
			Writer.WriteInteger<uint32>(static_cast<uint32>(Record.Value.size()));
			Writer.WriteBytes(Record.Value);
		});
		if (!Result) return Result;
		if (Writer.IsError()) return {.Error = ECookDependencyCodecError::ByteLimit, .Maximum = MaximumCookDependencyBytes};
		OutBytes = std::move(WriterBuffer);
		return {};
	}

	auto DecodeCookBuildDependencies(FByteView Bytes,
		std::vector<FCookBuildDependency>& OutRecords) -> FCookDependencyCodecResult
	{
		OutRecords.clear();
		if (Bytes.size() > MaximumCookDependencyBytes) return {.Error = ECookDependencyCodecError::ByteLimit, .Actual = Bytes.size(), .Maximum = MaximumCookDependencyBytes};
		FMemoryReader Reader(Bytes, {MaximumCookDependencyBytes, MaximumCookDependencyValueBytes});
		uint32 Version = 0, Count = 0;
		if (!Reader.ReadInteger<uint32>(Version) || Version != 1 || !Reader.ReadInteger<uint32>(Count)
			|| Count > MaximumCookDependencyRecords || Count > Reader.GetRemainingPayloadBytes() / 10)
			return {.Error = ECookDependencyCodecError::Header, .Actual = Count, .Maximum = MaximumCookDependencyRecords, .RemainingBytes = Reader.GetRemainingPayloadBytes(), .Version = Version};
		std::vector<FCookBuildDependency> Candidate;
		Candidate.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			FCookBuildDependency Record;
			uint8 Kind = 0;
			uint32 NameSize = 0, ValueSize = 0;
			FByteView Name, Value;
			if (!Reader.ReadInteger<uint8>(Kind) || !Reader.ReadInteger<uint32>(NameSize)
				|| NameSize == 0 || NameSize > 4096 || !Reader.ReadRegion(NameSize, Name, 4096)
				|| !Reader.ReadInteger<uint32>(ValueSize) || ValueSize > MaximumCookDependencyValueBytes
				|| !Reader.ReadRegion(ValueSize, Value, MaximumCookDependencyValueBytes))
				return {.Error = ECookDependencyCodecError::TruncatedRecord, .Kind = static_cast<ECookBuildDependencyKind>(Kind), .RecordIndex = Index, .Actual = ValueSize, .Maximum = MaximumCookDependencyValueBytes, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
			Record.Kind = static_cast<ECookBuildDependencyKind>(Kind);
			Record.LogicalName.assign(reinterpret_cast<const char*>(Name.data()), Name.size());
			Record.Value.assign(Value.begin(), Value.end());
			if (!Valid(Record) || (Index && !(Identity(Candidate.back()) < Identity(Record))))
				return {.Error = ECookDependencyCodecError::Noncanonical, .Kind = Record.Kind, .LogicalName = Record.LogicalName, .RecordIndex = Index};
			Candidate.push_back(std::move(Record));
		}
		if (!Reader.IsAtEnd()) return {.Error = ECookDependencyCodecError::TrailingBytes, .RemainingBytes = Reader.GetRemainingPayloadBytes()};
		OutRecords = std::move(Candidate);
		return {};
	}

	auto FingerprintCookBuildDependencies(std::span<const FCookBuildDependency> Records,
		FXxHash128& OutFingerprint) -> FCookDependencyCodecResult
	{
		OutFingerprint = {};
		FByteBuffer Bytes;
		if (const auto Encoded = EncodeCookBuildDependencies(Records, Bytes); !Encoded)
			return Encoded;
		OutFingerprint = FXxHash128::HashBuffer(Bytes);
		return {};
	}

	auto FormatCookDependencyGraphError(const FCookDependencyGraphResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookDependencyGraphError::None: return {};
		case ECookDependencyGraphError::GraphLimit: return "Cook dependency graph limit exceeded.";
		case ECookDependencyGraphError::Package: return "Invalid or duplicate Cook dependency package.";
		case ECookDependencyGraphError::Codec: return Result.CodecCause ? FormatCookDependencyCodecError(*Result.CodecCause) : "Cook dependency codec failure.";
		case ECookDependencyGraphError::GraphBound: return "Cook dependency graph bound exceeded.";
		case ECookDependencyGraphError::Declaration: return "Invalid or duplicate package dependency declaration.";
		case ECookDependencyGraphError::SourceIdentity: return "Cook dependency package lacks source identity.";
		case ECookDependencyGraphError::Conflict: return "Conflicting Cook dependency values: " + Result.LogicalName;
		case ECookDependencyGraphError::ExpansionBound: return "Expanded Cook dependency bound exceeded.";
		case ECookDependencyGraphError::MissingPackage: return "Missing Cook build dependency package: " + Result.Dependency.ToString();
		case ECookDependencyGraphError::MissingSource: return "Missing Cook build dependency source: " + Result.Dependency.ToString();
		}
		return {};
	}

	auto FCookDependencyGraphResult::ToInputResult() const -> FCookInputResult
	{
		if (*this) return {};
		const auto Status = Error == ECookDependencyGraphError::GraphLimit || Error == ECookDependencyGraphError::GraphBound
			|| Error == ECookDependencyGraphError::ExpansionBound ? ECookInputStatus::LimitExceeded : ECookInputStatus::InvalidDependency;
		return {Status, FormatCookDependencyGraphError(*this)};
	}

	auto FCookBuildDependencyGraph::Initialize(std::vector<FCookPackageBuildInputs> Graph) -> FCookDependencyGraphResult
	{
		Nodes.clear(); SourceIdentities.clear();
		FCookBuildDependencyGraph Candidate;
		if (Graph.size() > MaximumCookDependencyRecords) return {.Error = ECookDependencyGraphError::GraphLimit, .Records = Graph.size()};
		uint64 TotalBytes = 0, TotalEdges = 0;
		for (auto& Node : Graph)
		{
			if (!Node.Package.IsValid() || Candidate.Nodes.contains(Node.Package))
				return {.Error = ECookDependencyGraphError::Package, .Package = Node.Package};
			std::vector<FCookBuildDependency> Source;
			uint64 NodeBytes = 8;
			const auto Validated = VisitCanonicalDependencies(Node.Inputs, [&](const FCookBuildDependency& Input, uint64 Bytes) {
				NodeBytes = Bytes;
				if (Input.Kind == ECookBuildDependencyKind::SourcePackage || Input.Kind == ECookBuildDependencyKind::OwnedBulk)
					Source.push_back(Input);
			});
			if (!Validated) return {.Error = ECookDependencyGraphError::Codec, .Package = Node.Package, .CodecCause = Validated};
			TotalBytes += NodeBytes;
			TotalEdges += Node.Packages.size();
			if (TotalBytes > MaximumCookDependencyBytes || TotalEdges > MaximumCookDependencyRecords)
				return {.Error = ECookDependencyGraphError::GraphBound, .Package = Node.Package, .Bytes = TotalBytes, .Records = TotalEdges};
			std::unordered_set<FPackagePath> Unique;
			for (const auto& Dependency : Node.Packages)
				if (!Dependency.Package.IsValid() || !Unique.insert(Dependency.Package).second)
					return {.Error = ECookDependencyGraphError::Declaration, .Package = Node.Package, .Dependency = Dependency.Package};
			if (Source.empty()) return {.Error = ECookDependencyGraphError::SourceIdentity, .Package = Node.Package};
			FXxHash128 Digest;
			if (const auto Fingerprinted = FingerprintCookBuildDependencies(Source, Digest); !Fingerprinted)
				return {.Error = ECookDependencyGraphError::Codec, .Package = Node.Package, .CodecCause = Fingerprinted};
			FByteBuffer WriterStorage;
			FMemoryWriter Writer(WriterStorage);
			Writer.WriteHash128(Digest);
			Candidate.SourceIdentities.emplace(Node.Package, std::move(WriterStorage));
			Candidate.Nodes.emplace(Node.Package, std::move(Node));
		}
		*this = std::move(Candidate);
		return {};
	}

	auto FCookBuildDependencyGraph::Expand(const FPackagePath& Root,
		FCookExpandedDependencies& Out) const -> FCookDependencyGraphResult
	{
		Out = {};
		std::unordered_set<FPackagePath> Visited;
		std::vector<FPackagePath> Pending{Root};
		std::map<std::pair<ECookBuildDependencyKind, std::string>, FCookBuildDependency> Records;
		uint64 RetainedBytes = 0;
		auto Add = [&](const FCookBuildDependency& Input) -> FCookDependencyGraphResult {
			const auto Key = std::pair(Input.Kind, Input.LogicalName);
			const auto Existing = Records.find(Key);
			if (Existing != Records.end())
				return Existing->second == Input ? FCookDependencyGraphResult{} : FCookDependencyGraphResult{.Error = ECookDependencyGraphError::Conflict, .Package = Root, .Kind = Input.Kind, .LogicalName = Input.LogicalName};
			RetainedBytes += Input.LogicalName.size() + Input.Value.size() + 9;
			if (Records.size() >= MaximumCookDependencyRecords || RetainedBytes > MaximumCookDependencyBytes - 8)
				return {.Error = ECookDependencyGraphError::ExpansionBound, .Package = Root, .Kind = Input.Kind, .LogicalName = Input.LogicalName, .Bytes = RetainedBytes, .Records = Records.size()};
			Records.emplace(Key, Input);
			return {};
		};
		while (!Pending.empty())
		{
			const auto Path = Pending.back(); Pending.pop_back();
			if (!Visited.insert(Path).second) continue;
			const auto Found = Nodes.find(Path);
			if (Found == Nodes.end()) return {.Error = ECookDependencyGraphError::MissingPackage, .Package = Root, .Dependency = Path};
			Out.bComplete &= Found->second.bComplete;
			for (const auto& Input : Found->second.Inputs)
				if (const auto Added = Add(Input); !Added) return Added;
			for (const auto& Dependency : Found->second.Packages)
			{
				const auto Source = SourceIdentities.find(Dependency.Package);
				if (Source == SourceIdentities.end()) return {.Error = ECookDependencyGraphError::MissingSource, .Package = Path, .Dependency = Dependency.Package};
				if (const auto Added = Add({Dependency.bTransitive ? ECookBuildDependencyKind::TransitivePackage
					: ECookBuildDependencyKind::DirectPackage, Dependency.Package.ToString(), Source->second}); !Added) return Added;
				if (Dependency.bTransitive) Pending.push_back(Dependency.Package);
			}
		}
		Out.Records.reserve(Records.size());
		for (auto& [Key, Record] : Records) Out.Records.push_back(std::move(Record));
		if (const auto Result = FingerprintCookBuildDependencies(Out.Records, Out.Fingerprint); !Result)
			return {.Error = ECookDependencyGraphError::Codec, .Package = Root, .CodecCause = Result};
		return {};
	}
}
