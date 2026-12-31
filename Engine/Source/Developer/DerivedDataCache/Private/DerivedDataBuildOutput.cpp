#include "DerivedDataBuildOutput.h"
#include "DerivedDataBuildValidation.h"
#include "DerivedDataCacheRecordPrivate.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::DerivedData
{
	namespace
	{
		auto CanonicalObjectBytes(const FSharedByteBuffer& Bytes) -> uint64
		{
			// An owned CB object may be a named field retained from a manifest.
			// Its logical metadata budget uses the canonical unnamed root size.
			uint32 NameBytes = 0;
			if (!ReadLittleEndianAt(Bytes.GetBytes(), 1, NameBytes)) return Bytes.GetSize();
			return Bytes.GetSize() - NameBytes;
		}

		auto IsValidMessage(EBuildMessageSeverity Severity, std::string_view Text) -> bool
		{
			return Severity <= EBuildMessageSeverity::Error && Text.size() <= 4096
				&& Text.find('\0') == std::string_view::npos;
		}
		auto IsValidLog(const FBuildOutputLog& Log) -> bool
		{
			return Log.Severity <= EBuildLogSeverity::Error && !Log.Category.empty()
				&& Log.Category.size() <= 128 && Log.Text.size() <= 4096
				&& Log.Category.find('\0') == std::string::npos
				&& Log.Text.find('\0') == std::string::npos;
		}
	}

	struct FBuildOutput::FState
	{
		std::string Schema;
		uint32 SchemaVersion = 0;
		std::vector<FValueWithId> Values;
		std::vector<FBuildOutputMeta> Metadata;
		std::vector<FBuildOutputMessage> Messages;
		std::vector<FBuildOutputLog> Logs;
		std::vector<FBuildOutputMeta> Observations;
		uint64 MetadataBytes = 0;
		uint64 ObservationBytes = 0;
		uint64 TotalBytes = 0;
		bool HasError = false;

		auto Freeze(FBuildOutputLimits Limits) && -> std::expected<FBuildOutput, std::string>
		{
			for (const auto& Item : Metadata) MetadataBytes += CanonicalObjectBytes(Item.Object.GetBytes());
			for (const auto& Item : Observations) ObservationBytes += CanonicalObjectBytes(Item.Object.GetBytes());
			TotalBytes = MetadataBytes + ObservationBytes;
			for (const auto& Message : Messages)
			{
				HasError |= Message.Severity == EBuildMessageSeverity::Error;
				TotalBytes += Message.Text.size();
			}
			for (const auto& Log : Logs)
			{
				HasError |= Log.Severity == EBuildLogSeverity::Error;
				TotalBytes += Log.Category.size() + Log.Text.size();
			}
			if (HasError) Values.clear();
			for (const auto& Item : Values)
			{
				if (Item.Value.GetRawSize() > UINT64_MAX - TotalBytes) return std::unexpected("Build output size overflow.");
				TotalBytes += Item.Value.GetRawSize();
			}
			FBuildOutput Output;
			Output.State = std::make_shared<const FState>(std::move(*this));
			if (auto Valid = Output.CheckLimits(Limits); !Valid) return std::unexpected(std::move(Valid.error()));
			return Output;
		}
	};
	struct FBuildOutputBuilder::FState
	{
		FBuildOutput::FState Data;
		FBuildOutputLimits Limits;
		std::string Error;
	};
	auto MakeBuildMetadata(FSharedByteBuffer Payload) -> std::expected<FCbObject, std::string>
	{ FCbWriter Writer; Writer.AddBinary(std::move(Payload), "Payload"); return Writer.SaveObject(); }
	auto GetBuildMetadataPayload(const FBuildOutput& Output, FValueId Id) -> FSharedByteBuffer
	{ const auto Field = Output.FindMeta(Id).Find("Payload"); const auto Payload = Field.AsBinary(); return Payload ? *Payload : FSharedByteBuffer{}; }

	auto FBuildOutput::MakeError(std::string Diagnostic) -> FBuildOutput
	{
		FBuildOutputBuilder Builder("Build.Diagnostics", 1);
		Builder.AddLog("DerivedData", EBuildLogSeverity::Error, Private::BuildErrorText(std::move(Diagnostic)));
		return std::move(Builder).Build().value();
	}

	auto FBuildOutput::CheckLimits(FBuildOutputLimits Limits) const -> std::expected<void, std::string>
	{
		if (!State) return std::unexpected("Build output is empty.");
		if (State->Values.size() > Limits.MaximumValues || State->Metadata.size() > Limits.MaximumMetadata
			|| State->Messages.size() > Limits.MaximumMessages || State->Logs.size() > Limits.MaximumLogs
			|| State->Observations.size() > Limits.MaximumObservations)
			return std::unexpected("Build output table limit exceeded.");
		if (State->MetadataBytes > Limits.MaximumMetadataBytes
			|| State->ObservationBytes > Limits.MaximumObservationBytes
			|| State->TotalBytes > Limits.MaximumTotalBytes)
			return std::unexpected("Build output byte limit exceeded.");
		return {};
	}

	FBuildOutputBuilder::FBuildOutputBuilder(std::string Schema, uint32 SchemaVersion, FBuildOutputLimits Limits)
		: State(std::make_unique<FState>())
	{ State->Data.Schema = std::move(Schema); State->Data.SchemaVersion = SchemaVersion; State->Limits = Limits; }
	FBuildOutputBuilder::~FBuildOutputBuilder() = default;
	auto FBuildOutputBuilder::AddValue(FValueId Id, FSharedByteBuffer Data) -> bool
	{
		return AddValue(Id, FValue(std::move(Data)));
	}
	auto FBuildOutputBuilder::AddValue(FValueId Id, FValue Value) -> bool
	{
		if (!State) return false;
		if (State->Data.Values.size() < State->Limits.MaximumValues
			&& Private::AddValue(State->Data.Values, Id, std::move(Value))) return true;
		State->Error = "Build output value is invalid, duplicated, or exceeds its count limit.";
		return false;
	}
	auto FBuildOutputBuilder::AddMeta(FValueId Id, FCbObject Object) -> bool
	{
		if (!State) return false;
		if (Id.IsNull() || !Object.IsValid()) { State->Error = "Build output metadata is invalid."; return false; }
		if (State->Data.Metadata.size() >= State->Limits.MaximumMetadata) { State->Error = "Build output metadata limit exceeded."; return false; }
		if (std::ranges::any_of(State->Data.Metadata, [&](const auto& Item) { return Item.Id == Id; })) { State->Error = "Duplicate build output metadata ID."; return false; }
		State->Data.Metadata.push_back({Id, std::move(Object)}); return true;
	}
	auto FBuildOutputBuilder::AddObservation(FValueId Id, FCbObject Object) -> bool
	{
		if (!State) return false;
		if (Id.IsNull() || !Object.IsValid() || State->Data.Observations.size() >= State->Limits.MaximumObservations
			|| std::ranges::any_of(State->Data.Observations, [&](const auto& Item) { return Item.Id == Id; }))
		{ State->Error = "Build observation is invalid, duplicated, or exceeds its count limit."; return false; }
		State->Data.Observations.push_back({Id, std::move(Object)}); return true;
	}
	auto FBuildOutputBuilder::AddMessage(EBuildMessageSeverity Severity, std::string Text) -> bool
	{
		if (!State) return false;
		FBuildOutputMessage Message{Severity, std::move(Text)};
		if (State->Data.Messages.size() >= State->Limits.MaximumMessages || !IsValidMessage(Severity, Message.Text))
		{ State->Error = "Build output message limit exceeded."; return false; }
		State->Data.Messages.push_back(std::move(Message)); return true;
	}
	auto FBuildOutputBuilder::AddLog(std::string Category, EBuildLogSeverity Severity,
		std::string Text) -> bool
	{
		if (!State) return false;
		FBuildOutputLog Log{std::move(Category), Severity, std::move(Text)};
		if (State->Data.Logs.size() >= State->Limits.MaximumLogs
			|| !IsValidLog(Log))
		{ State->Error = "Build output log limit exceeded."; return false; }
		State->Data.Logs.push_back(std::move(Log)); return true;
	}
	auto FBuildOutputBuilder::Build() && -> std::expected<FBuildOutput, std::string>
	{
		auto Builder = std::move(State);
		if (!Builder) return std::unexpected("Build output builder is no longer mutable.");
		if (!Private::IsBuildValueIdentifier(Builder->Data.Schema) || !Builder->Data.SchemaVersion)
			return std::unexpected("Build output schema is invalid.");
		if (!Builder->Error.empty())
		{
			FBuildOutputMessage Message{EBuildMessageSeverity::Error, Builder->Error.substr(0, 4096)};
			const uint32 MaximumMessages = Builder->Limits.MaximumMessages;
			if (MaximumMessages == 0) return std::unexpected(std::move(Builder->Error));
			if (Builder->Data.Messages.size() >= MaximumMessages) Builder->Data.Messages.back() = std::move(Message);
			else Builder->Data.Messages.push_back(std::move(Message));
		}
		std::ranges::sort(Builder->Data.Metadata, {}, &FBuildOutputMeta::Id);
		std::ranges::sort(Builder->Data.Observations, {}, &FBuildOutputMeta::Id);
		return std::move(Builder->Data).Freeze(Builder->Limits);
	}
	auto FBuildOutput::HasError() const -> bool { return State && State->HasError; }
	auto FBuildOutput::HasLogs() const -> bool { return State && !State->Logs.empty(); }
	auto FBuildOutput::GetSchema() const -> std::string_view { return State ? State->Schema : std::string_view{}; }
	auto FBuildOutput::GetSchemaVersion() const -> uint32 { return State ? State->SchemaVersion : 0; }
	auto FBuildOutput::GetValues() const -> std::span<const FValueWithId> { return State ? std::span(State->Values) : std::span<const FValueWithId>{}; }
	auto FBuildOutput::GetMetadata() const -> std::span<const FBuildOutputMeta> { return State ? std::span(State->Metadata) : std::span<const FBuildOutputMeta>{}; }
	auto FBuildOutput::GetObservations() const -> std::span<const FBuildOutputMeta> { return State ? std::span(State->Observations) : std::span<const FBuildOutputMeta>{}; }
	auto FBuildOutput::GetMessages() const -> std::span<const FBuildOutputMessage> { return State ? std::span(State->Messages) : std::span<const FBuildOutputMessage>{}; }
	auto FBuildOutput::GetLogs() const -> std::span<const FBuildOutputLog> { return State ? std::span(State->Logs) : std::span<const FBuildOutputLog>{}; }
	auto FBuildOutput::FindValue(FValueId Id) const -> const FValue* { const auto Values = GetValues(); const auto It = std::ranges::lower_bound(Values, Id, {}, &FValueWithId::Id); return It != Values.end() && It->Id == Id ? &It->Value : nullptr; }
	auto FBuildOutput::FindMeta(FValueId Id) const -> FCbObjectView { const auto Meta = GetMetadata(); const auto It = std::ranges::lower_bound(Meta, Id, {}, &FBuildOutputMeta::Id); return It != Meta.end() && It->Id == Id ? It->Object.GetView() : FCbObjectView{}; }

	auto FBuildOutput::Save(const FCacheKey& Key) const -> std::expected<FCacheRecord, FCacheError>
	{
		if (!State) return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cannot save empty output."});
		constexpr auto MetaLimits = Private::RecordCbLimits;
		FCbWriter Root(MetaLimits), Metadata(MetaLimits), Messages(MetaLimits);
		Root.AddUInt64(1, "BuildOutput");
		Root.AddString(std::string(GetSchema()), "Schema");
		Root.AddUInt64(GetSchemaVersion(), "Version");
		for (const auto& Item : GetMetadata())
		{
			FCbWriter Meta(MetaLimits);
			Meta.AddObjectId({Item.Id.GetBytes()}, "Id");
			Meta.AddObject(Item.Object, "Object");
			auto Object = Meta.SaveObject();
			if (!Object || !Metadata.AddObject(std::move(*Object))) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build cache metadata exceeds its bound."});
		}
		auto AddDiagnostic = [&](uint8 Severity, const std::string& Text, const std::string* Category) {
			FCbWriter Message(MetaLimits);
			Message.AddUInt64(Severity, "Severity");
			Message.AddString(Text, "Text");
			if (Category) Message.AddString(*Category, "Category");
			auto Object = Message.SaveObject();
			return Object && Messages.AddObject(std::move(*Object));
		};
		for (const auto& Item : GetMessages())
			if (!AddDiagnostic(uint8(Item.Severity), Item.Text, nullptr))
				return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build cache messages exceed their bound."});
		for (const auto& Item : GetLogs())
			if (!AddDiagnostic(uint8(Item.Severity), Item.Text, &Item.Category))
				return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build cache logs exceed their bound."});
		auto MetaArray = Metadata.SaveArray(), MessageArray = Messages.SaveArray();
		if (!MetaArray || !MessageArray) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build cache metadata encoding failed."});
		Root.AddArray(std::move(*MetaArray), "Metadata");
		Root.AddArray(std::move(*MessageArray), "Messages");
		auto Meta = Root.SaveObject();
		if (!Meta) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, std::move(Meta.error())});
		FCacheRecordBuilder Record(Key);
		Record.SetMeta(std::move(*Meta));
		for (const auto& Value : GetValues())
			Record.AddValue(Value.Id, Value.Value);
		return std::move(Record).Build();
	}

	auto FBuildOutput::Load(const FCacheRecord& Record, FBuildOutputLimits Limits) -> std::expected<FBuildOutput, FCacheError>
	{
		auto Corrupt = [] { return std::unexpected(FCacheError{ECacheError::Corrupt, "Cache record has invalid build metadata."}); };
		if (!Record.IsValid()) return Corrupt();
		const auto Meta = Record.GetMeta();
		const auto Root = Meta.GetView();
		const auto Schema = Root.Find("Schema").AsString();
		const auto Version = Root.Find("Version").AsUInt64();
		const auto Metadata = Root.Find("Metadata").AsArray(), Messages = Root.Find("Messages").AsArray();
		if (Root.Num() != 5 || Root.Find("BuildOutput").AsUInt64() != 1 || !Schema || !Private::IsBuildValueIdentifier(*Schema) || !Version || !*Version || *Version > UINT32_MAX
			|| !Metadata.IsValid() || !Messages.IsValid()) return Corrupt();
		if (Record.GetValues().size() > Limits.MaximumValues || Metadata.Num() > Limits.MaximumMetadata
			|| Messages.Num() > uint64(Limits.MaximumMessages) + Limits.MaximumLogs)
			return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build output table limit exceeded."});
		FState Data;
		Data.Schema = *Schema;
		Data.SchemaVersion = uint32(*Version);
		Data.Values.assign(Record.GetValues().begin(), Record.GetValues().end());
		Data.Metadata.reserve(Metadata.Num());
		Data.Messages.reserve(Messages.Num());
		FValueId Previous;
		for (const auto& Field : Metadata.GetFields())
		{
			const auto Entry = Field.AsObject();
			const auto Id = Entry.Find("Id").AsObjectId();
			const auto Object = Entry.Find("Object");
			if (Entry.Num() != 2 || !Id) return Corrupt();
			const auto ValueId = FValueId::FromBytes(Id->Bytes);
			if (ValueId.IsNull() || (!Previous.IsNull() && Previous >= ValueId)) return Corrupt();
			auto Loaded = FCbObject::TryLoad(Object.GetBytes(), Private::RecordCbLimits);
			if (!Loaded) return Corrupt();
			Data.Metadata.push_back({ValueId, std::move(*Loaded)});
			Previous = ValueId;
		}
		for (const auto& Field : Messages.GetFields())
		{
			const auto Entry = Field.AsObject();
			const auto Severity = Entry.Find("Severity").AsUInt64();
			const auto Text = Entry.Find("Text").AsString();
			if (!Severity || !Text || Text->size() > 4096) return Corrupt();
			if (const auto FieldCategory = Entry.Find("Category"); FieldCategory.IsValid())
			{
				const auto Category = FieldCategory.AsString();
				if (Entry.Num() != 3 || !Category || *Severity > uint8(EBuildLogSeverity::Error) || Category->size() > 128)
					return Corrupt();
				auto& Log = Data.Logs.emplace_back(std::string(*Category), EBuildLogSeverity(*Severity), std::string(*Text));
				if (!IsValidLog(Log)) return Corrupt();
			}
			else
			{
				if (Entry.Num() != 2 || *Severity > uint8(EBuildMessageSeverity::Error)
					|| !IsValidMessage(EBuildMessageSeverity(*Severity), *Text)) return Corrupt();
				Data.Messages.push_back({EBuildMessageSeverity(*Severity), std::string(*Text)});
			}
		}
		auto Output = std::move(Data).Freeze(Limits);
		if (!Output) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, std::move(Output.error())});
		if (Output->HasError() && !Record.GetValues().empty()) return Corrupt();
		return std::move(*Output);
	}
} // namespace Durin::DerivedData
