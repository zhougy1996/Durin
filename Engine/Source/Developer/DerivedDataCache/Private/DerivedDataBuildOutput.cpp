#include "DerivedDataBuildOutput.h"
#include "DerivedDataBuildValidation.h"
#include "DerivedDataCacheRecordPrivate.h"
#include "Misc/StringConvert.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::DerivedData
{
	namespace
	{
		auto UnnamedObjectBytes(const FSharedByteBuffer& Bytes) -> uint64
		{
			// An owned CB object may be a named field retained from a manifest.
			// Its logical metadata budget uses the unnamed root size.
			uint32 NameBytes = 0;
			if (!ReadLittleEndianAt(Bytes.GetBytes(), 1, NameBytes)) return Bytes.GetSize();
			return Bytes.GetSize() - NameBytes;
		}

		auto IsValidMessage(uint8 Severity, std::string_view Text) -> bool
		{
			return Severity <= uint8(EBuildMessageSeverity::Error) && Text.size() <= 4096
				&& Text.find('\0') == std::string_view::npos;
		}
		auto IsValidLog(uint8 Severity, std::string_view Category, std::string_view Text) -> bool
		{
			return Severity <= uint8(EBuildLogSeverity::Error) && !Category.empty()
				&& Category.size() <= 128 && Text.size() <= 4096
				&& Category.find('\0') == std::string_view::npos && Text.find('\0') == std::string_view::npos;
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
			for (const auto& Item : Metadata) MetadataBytes += UnnamedObjectBytes(Item.Object.GetBytes());
			for (const auto& Item : Observations) ObservationBytes += UnnamedObjectBytes(Item.Object.GetBytes());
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
	auto MakeBuildMetadata(FByteView Payload) -> FCbObject
	{ FCbWriter Writer; Writer.AddBinary(Payload, "Payload"); return Writer.SaveObject(); }
	auto GetBuildMetadataPayload(const FBuildOutput& Output, FValueId Id) -> FSharedByteBuffer
	{
		const auto* Meta = Output.FindMeta(Id);
		return Meta ? Meta->Find("Payload").AsBinary() : FSharedByteBuffer{};
	}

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
		if (State->Data.Messages.size() >= State->Limits.MaximumMessages || !IsValidMessage(uint8(Severity), Text))
		{ State->Error = "Build output message limit exceeded."; return false; }
		State->Data.Messages.push_back({Severity, std::move(Text)}); return true;
	}
	auto FBuildOutputBuilder::AddLog(std::string Category, EBuildLogSeverity Severity,
		std::string Text) -> bool
	{
		if (!State) return false;
		if (State->Data.Logs.size() >= State->Limits.MaximumLogs
			|| !IsValidLog(uint8(Severity), Category, Text))
		{ State->Error = "Build output log limit exceeded."; return false; }
		State->Data.Logs.push_back({std::move(Category), Severity, std::move(Text)}); return true;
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
	auto FBuildOutput::FindMeta(FValueId Id) const -> const FCbObject*
	{
		const auto Metadata = GetMetadata();
		const auto It = std::ranges::lower_bound(Metadata, Id, {}, &FBuildOutputMeta::Id);
		return It != Metadata.end() && It->Id == Id ? &It->Object : nullptr;
	}

	auto FBuildOutput::Save(const FCacheKey& Key) const -> std::expected<FCacheRecord, FCacheError>
	{
		if (!State) return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cannot save empty output."});
		FCbWriter Root;
		Root.AddUInt64(1, "BuildOutput");
		Root.BeginArray("Messages");
		auto AddDiagnostic = [&](uint8 Severity, std::string_view Text, const std::string* Category)
		{
			Root.BeginObject();
			if (Category) Root.AddString(*Category, "Category");
			Root.AddUInt64(Severity, "Severity");
			Root.AddString(Text, "Text");
			Root.EndObject();
		};
		for (const auto& Item : GetMessages())
		{
			if (!StringUtils::IsValidUtf8(Item.Text))
				return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Build message is not valid UTF-8."});
			AddDiagnostic(uint8(Item.Severity), Item.Text, nullptr);
		}
		for (const auto& Item : GetLogs())
		{
			if (!StringUtils::IsValidUtf8(Item.Category) || !StringUtils::IsValidUtf8(Item.Text))
				return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Build log is not valid UTF-8."});
			AddDiagnostic(uint8(Item.Severity), Item.Text, &Item.Category);
		}
		Root.EndArray();
		Root.BeginArray("Metadata");
		for (const auto& Item : GetMetadata())
		{
			Root.BeginObject();
			Root.AddObjectId({Item.Id.GetBytes()}, "Id");
			Root.AddObject(Item.Object.GetView(), "Object");
			Root.EndObject();
		}
		Root.EndArray();
		Root.AddString(GetSchema(), "Schema");
		Root.AddUInt64(GetSchemaVersion(), "Version");
		FCacheRecordBuilder Record(Key);
		Record.SetMeta(Root.SaveObject());
		for (const auto& Value : GetValues())
			Record.AddValue(Value.Id, Value.Value);
		return std::move(Record).Build();
	}

	auto FBuildOutput::Load(const FCacheRecord& Record, FBuildOutputLimits Limits) -> std::expected<FBuildOutput, FCacheError>
	{
		auto Corrupt = [] { return std::unexpected(FCacheError{ECacheError::Corrupt, "Cache record has invalid build metadata."}); };
		if (!Record.IsValid()) return Corrupt();
		const auto& Meta = Record.GetMeta();
		static constexpr std::string_view RootNames[]{"BuildOutput", "Schema", "Version", "Metadata", "Messages"};
		auto [Format, SchemaField, VersionField, MetadataField, MessagesField] = Private::ReadRecordFields(Meta.GetView(), RootNames);
		const auto Schema = SchemaField.AsString();
		const auto Version = VersionField.AsUInt32();
		const auto Metadata = MetadataField.AsArrayView();
		const auto Messages = MessagesField.AsArrayView();
		if (Format.AsUInt32() != 1 || !Private::IsBuildValueIdentifier(Schema) || Version == 0
			|| !Metadata.IsValid() || !Messages.IsValid()) return Corrupt();
		if (Record.GetValues().size() > Limits.MaximumValues || Metadata.Num() > Limits.MaximumMetadata
			|| Messages.Num() > uint64(Limits.MaximumMessages) + Limits.MaximumLogs)
			return std::unexpected(FCacheError{ECacheError::ValueTooLarge, "Build output table limit exceeded."});
		FState Data;
		Data.Schema = Schema;
		Data.SchemaVersion = Version;
		Data.Values.assign(Record.GetValues().begin(), Record.GetValues().end());
		Data.Metadata.reserve(Metadata.Num());
		Data.Messages.reserve(Messages.Num());
		FValueId Previous;
		for (auto Entry : Metadata)
		{
			static constexpr std::string_view MetadataNames[]{"Id", "Object"};
			auto [Id, ObjectField] = Private::ReadRecordFields(Entry.AsObjectView(), MetadataNames);
			const auto ValueId = FValueId::FromBytes(Id.AsObjectId().Bytes);
			if (ValueId.IsNull() || (!Previous.IsNull() && Previous >= ValueId)) return Corrupt();
			auto Object = FCbField::MakeView(ObjectField, Meta.GetBytes()).AsObject();
			if (!Object.IsValid()) return Corrupt();
			Data.Metadata.push_back({ValueId, std::move(Object)});
			Previous = ValueId;
		}
		for (auto Entry : Messages)
		{
			static constexpr std::string_view DiagnosticNames[]{"Severity", "Text", "Category"};
			auto [SeverityField, TextField, CategoryField] = Private::ReadRecordFields(Entry.AsObjectView(), DiagnosticNames);
			const auto Severity = SeverityField.AsUInt8(UINT8_MAX);
			const auto Text = TextField.AsString();
			if (TextField.HasError()) return Corrupt();
			if (CategoryField.IsValid())
			{
				const auto Category = CategoryField.AsString();
				if (!IsValidLog(Severity, Category, Text) || !StringUtils::IsValidUtf8(Category)
					|| !StringUtils::IsValidUtf8(Text)) return Corrupt();
				Data.Logs.emplace_back(std::string(Category), EBuildLogSeverity(Severity), std::string(Text));
			}
			else
			{
				if (!IsValidMessage(Severity, Text) || !StringUtils::IsValidUtf8(Text)) return Corrupt();
				Data.Messages.push_back({EBuildMessageSeverity(Severity), std::string(Text)});
			}
		}
		auto Output = std::move(Data).Freeze(Limits);
		if (!Output) return std::unexpected(FCacheError{ECacheError::ValueTooLarge, std::move(Output.error())});
		if (Output->HasError() && !Record.GetValues().empty()) return Corrupt();
		return std::move(*Output);
	}
} // namespace Durin::DerivedData
