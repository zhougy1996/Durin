#include "Shader/ShaderCookedLibrary.h"

#include "Hash/XxHash.h"
#include "HAL/PlatformFile.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderLibraryMetadata.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 LibraryMagic = 0x424c5344; // DSLB
		constexpr uint32 LibrarySchemaVersion = ShaderCookedLibrarySchemaVersion;
		// Request hashing evolves independently of the DSLB wire layout.
		// Retain the existing hash domain so current request identities stay stable.
		// Exact runtime request inputs are independent of compiled-output/container schemas.
		constexpr uint32 RuntimeRequestIdentityVersion = 6;
		constexpr uint32 LibraryHeaderSize = 108;
		constexpr uint32 LibraryDirectoryRecordSize = 80;
		constexpr uint64 LibraryAlignment = 16;
		constexpr uint32 StageCodeFlag = 1;
		constexpr uint32 MaximumLibraryRecords = 65'536;
		constexpr uint64 MaximumLibraryBytes = 4ull * 1024ull * 1024ull * 1024ull;
		constexpr uint64 DirectoryDigestOffset = 92;

		struct FRegisteredRequest
		{
			uint64 Handle = 0;
			FShaderRuntimeRequest Request;
			std::vector<const FShaderType*> BuildTypes;
			EShaderRequestEligibility Eligibility =
				EShaderRequestEligibility::GameAndEditor;
		};

		struct FDirectoryRecord
		{
			FXxHash128 RuntimeIdentity;
			FXxHash128 ProductionIdentity;
			FXxHash128 PayloadDigest;
			uint64 Offset = 0;
			uint64 Size = 0;
			uint32 MemberCount = 0;
			uint32 Flags = 0;
		};

		struct FRegistry
		{
			std::mutex Mutex;
			std::vector<FRegisteredRequest> Requests;
			uint64 NextHandle = 1;
			bool bFrozen = false;
			EShaderTargetPlatform FrozenPlatform = EShaderTargetPlatform::Invalid;
			EShaderTargetProfile FrozenProfile = EShaderTargetProfile::Invalid;
			std::vector<FShaderRuntimeRequest> FrozenRequests;
		};

		auto Registry() -> FRegistry&
		{
			// Process-lifetime registry: cross-DLL registrations may retire during
			// CRT teardown after ordinary function-local static destruction.
			static FRegistry* Value = new FRegistry;
			return *Value;
		}

		auto IsValidFrequency(EShaderFrequency Frequency) -> bool
		{
			return static_cast<uint32>(Frequency)
				< static_cast<uint32>(EShaderFrequency::Count);
		}

		auto IsValidTarget(
			EShaderTargetPlatform Platform,
			EShaderTargetProfile Profile) -> bool
		{
			return (Platform == EShaderTargetPlatform::Win64
				|| Platform == EShaderTargetPlatform::MacOS)
				&& (Profile == EShaderTargetProfile::Game
					|| Profile == EShaderTargetProfile::EditorValidation);
		}

		auto TargetForPlatform(EShaderTargetPlatform Platform, EShaderTargetProfile Profile) -> FShaderTargetIdentity
		{
			return Platform == EShaderTargetPlatform::MacOS
				? (Profile == EShaderTargetProfile::Game ? MetalLibraryShaderTarget : MetalShaderTarget) : VulkanShaderTarget;
		}

		auto IsEligible(
			EShaderRequestEligibility Eligibility,
			EShaderTargetProfile Profile) -> bool
		{
			return Eligibility == EShaderRequestEligibility::GameAndEditor
				|| Profile == EShaderTargetProfile::EditorValidation;
		}

		template<typename TBuilder>
		auto UpdateString(TBuilder& Builder, std::string_view Value) -> void
		{
			Builder.UpdateValue(static_cast<uint64>(Value.size()));
			Builder.Update(Value);
		}

#if DURIN_WITH_EDITOR
		auto AlignUp(uint64 Value, uint64 Alignment, uint64& OutValue) -> bool
		{
			if (Alignment == 0 || Value > std::numeric_limits<uint64>::max()
				- (Alignment - 1)) return false;
			OutValue = (Value + Alignment - 1) & ~(Alignment - 1);
			return true;
		}

		auto AddChecked(uint64 Left, uint64 Right, uint64& OutValue) -> bool
		{
			if (Right > std::numeric_limits<uint64>::max() - Left) return false;
			OutValue = Left + Right;
			return true;
		}
#endif

		auto HashDirectory(FByteView Header, FByteView Directory) -> FXxHash128
		{
			FXxHash128Builder Builder;
			Builder.Update(Header.first(DirectoryDigestOffset));
			constexpr std::array<std::byte, 16> Zeros{};
			Builder.Update(Zeros);
			Builder.Update(Directory);
			return Builder.Finalize();
		}

#if DURIN_WITH_EDITOR
		auto WriteHash(FMemoryWriter& Writer, const FXxHash128& Hash) -> void
		{
			Writer.WriteInteger<uint64>(Hash.HashLow);
			Writer.WriteInteger<uint64>(Hash.HashHigh);
		}
#endif

		auto ReadHash(FMemoryReader& Reader, FXxHash128& Hash) -> bool
		{
			return Reader.ReadInteger<uint64>(Hash.HashLow) && Reader.ReadInteger<uint64>(Hash.HashHigh);
		}
	}

	struct FShaderCookedLibrary::FState
	{
		FShaderTargetIdentity Target;
		std::unique_ptr<IFileHandle> File;
		uint64 Size = 0;
		mutable std::mutex ReadMutex;

		auto Read(uint64 Offset, std::span<std::byte> Destination) const -> bool
		{
			std::lock_guard Lock(ReadMutex);
				return File->ReadAt(reinterpret_cast<uint8*>(Destination.data()), Destination.size(), Offset);
		}

		auto LoadPayload(const FDirectoryRecord& Entry, std::string* OutError) const -> FSharedByteBuffer
		{
			FByteBuffer Bytes(static_cast<size_t>(Entry.Size));
			if (!Read(Entry.Offset, Bytes))
			{
				if (OutError) *OutError = std::format("Cannot read shader payload {}.", Entry.RuntimeIdentity.ToString());
				return {};
			}
			if (FXxHash128::HashBuffer(Bytes) != Entry.PayloadDigest)
			{
				if (OutError) *OutError = std::format("Shader payload checksum mismatch for {}.", Entry.RuntimeIdentity.ToString());
				return {};
			}
			return FSharedByteBuffer::Take(std::move(Bytes));
		}

		std::vector<FDirectoryRecord> Directory;
		auto Find(FXxHash128 Key) const -> const FDirectoryRecord*
		{
			const auto It = std::ranges::lower_bound(Directory, Key, std::less<FXxHash128>{}, &FDirectoryRecord::RuntimeIdentity);
			return It != Directory.end() && It->RuntimeIdentity == Key ? &*It : nullptr;
		}
	};

	FShaderRequestRegistration::~FShaderRequestRegistration()
	{
		(void)Reset();
	}

	FShaderRequestRegistration::FShaderRequestRegistration(
		FShaderRequestRegistration&& Other) noexcept
		: Handle(std::exchange(Other.Handle, 0))
	{
	}

	auto FShaderRequestRegistration::operator=(
		FShaderRequestRegistration&& Other) noexcept
		-> FShaderRequestRegistration&
	{
		if (this != &Other)
		{
			(void)Reset();
			Handle = std::exchange(Other.Handle, 0);
		}
		return *this;
	}

	auto FShaderRequestRegistration::Reset() -> FShaderOperationResult
	{
		if (Handle == 0)
		{
			return {};
		}
		FRegistry& State = Registry();
		std::lock_guard Lock(State.Mutex);
		if (State.bFrozen)
		{
			return std::unexpected(std::string("Shader request retirement is forbidden after inventory freeze."));
		}
		std::erase_if(State.Requests,
			[Handle = Handle](const FRegisteredRequest& Request) {
				return Request.Handle == Handle;
			});
		Handle = 0;
		return {};
	}

	auto BuildShaderRuntimeRequestIdentity(const FShaderRuntimeRequest& Request, FXxHash128& OutIdentity) -> FShaderOperationResult
	{
		OutIdentity = {};
		if (!IsValidTarget(Request.TargetPlatform, Request.TargetProfile)
			|| (Request.Category != EShaderRuntimeRequestCategory::GlobalSet
				&& Request.Category != EShaderRuntimeRequestCategory::FeatureProgram)
			|| Request.Owner.empty() || Request.Owner.size() > 256
			|| Request.Name.empty() || Request.Name.size() > 512
			|| Request.Members.empty() || Request.Members.size() > ShaderCompiledOutput::MaximumEntryPoints)
			return std::unexpected(std::string("Shader runtime request header is invalid."));
		std::string_view Previous;
		for (const FShaderRuntimeRequestMember& Member : Request.Members)
		{
			if (Member.TypeName.empty() || Member.TypeName.size() > 512
				|| Member.EntryPoint.empty() || Member.EntryPoint.size() > 512
				|| !IsValidFrequency(Member.Frequency)
				|| (!Previous.empty() && !(Previous < Member.TypeName)))
				return std::unexpected(std::string("Shader runtime request members are invalid or non-canonical."));
			Previous = Member.TypeName;
		}
		FXxHash128Builder Builder;
		UpdateString(Builder, "DurinShaderRuntimeRequest");
		Builder.UpdateValue(RuntimeRequestIdentityVersion);
		Builder.UpdateValue(static_cast<uint32>(Request.TargetPlatform));
		Builder.UpdateValue(static_cast<uint32>(Request.TargetProfile));
		Builder.UpdateValue(static_cast<uint32>(Request.Category));
		UpdateString(Builder, Request.Owner);
		UpdateString(Builder, Request.Name);
		Builder.UpdateValue(static_cast<uint32>(Request.Members.size()));
		for (const FShaderRuntimeRequestMember& Member : Request.Members)
		{
			UpdateString(Builder, Member.TypeName);
			UpdateString(Builder, Member.EntryPoint);
			Builder.UpdateValue(static_cast<uint32>(Member.Frequency));
			Builder.UpdateValue(Member.ParameterSchemaIdentity.HashLow);
			Builder.UpdateValue(Member.ParameterSchemaIdentity.HashHigh);
		}
		OutIdentity = Builder.Finalize();

		return {};
	}

	static auto MakeShaderRuntimeRequestMember(const FShaderType& Type)
		-> std::expected<FShaderRuntimeRequestMember, std::string>
	{
		if (Type.GetCategory() == EShaderTypeCategory::Material || Type.GetCategory() == EShaderTypeCategory::MeshMaterial)
			return std::unexpected("Material shaders must be cooked through their material shader map.");
		const auto Layout = Type.GetParameterLayout();
		if (!Layout) return std::unexpected(Layout.error());
		return FShaderRuntimeRequestMember{std::string(Type.GetName()), std::string(Type.GetEntryPoint()),
			Type.GetFrequency(), *Layout ? (*Layout)->Identity : FXxHash128{}};
	}

	auto RegisterShaderRuntimeRequest(
		FShaderRuntimeRequest Request,
		EShaderRequestEligibility Eligibility,
		FShaderRequestRegistration& OutRegistration,
		std::span<const FShaderType* const> BuildTypes) -> FShaderOperationResult
	{
		OutRegistration = {};
		std::vector<const FShaderType*> CanonicalBuildTypes(
			BuildTypes.begin(), BuildTypes.end());
		if (!CanonicalBuildTypes.empty())
		{
			if (std::ranges::any_of(CanonicalBuildTypes,
				[](const FShaderType* Type) { return Type == nullptr; }))
			{
				return std::unexpected(std::string("Shader request contains a null build type."));
			}
			std::ranges::sort(CanonicalBuildTypes, {},
				[](const FShaderType* Type) { return Type->GetName(); });
			Request.Members.clear();
			for (const FShaderType* Type : CanonicalBuildTypes)
			{
				auto Member = MakeShaderRuntimeRequestMember(*Type);
				if (!Member) return std::unexpected(Member.error());
				Request.Members.push_back(std::move(*Member));
			}
		}
		else
		{
			std::ranges::sort(Request.Members, {},
				&FShaderRuntimeRequestMember::TypeName);
		}
		Request.TargetPlatform = EShaderTargetPlatform::Win64;
		Request.TargetProfile = Eligibility == EShaderRequestEligibility::EditorOnly
			? EShaderTargetProfile::EditorValidation : EShaderTargetProfile::Game;
		FXxHash128 Identity;
		FShaderOperationResult Error;
		if (!(Error = BuildShaderRuntimeRequestIdentity(Request, Identity)))
		{
			return Error;
		}
		FRegistry& State = Registry();
		std::lock_guard Lock(State.Mutex);
		if (State.bFrozen)
		{
			return std::unexpected(std::string("Shader request registration is forbidden after inventory freeze."));
		}
		for (const FRegisteredRequest& Existing : State.Requests)
		{
			if (Existing.Request.Owner == Request.Owner
				&& Existing.Request.Name == Request.Name)
			{
				return std::unexpected(std::string("Shader request owner/name is already registered."));
			}
		}
		const uint64 Handle = State.NextHandle++;
		State.Requests.push_back({Handle, std::move(Request),
			std::move(CanonicalBuildTypes),
			Eligibility});
		OutRegistration = FShaderRequestRegistration(Handle);
		return {};
	}

	auto GetShaderRuntimeRequestBuildTypes(
		const FShaderRuntimeRequest& Request,
		std::vector<const FShaderType*>& OutTypes) -> FShaderOperationResult
	{
		OutTypes.clear();
		FRegistry& State = Registry();
		std::lock_guard Lock(State.Mutex);
		const auto Found = std::ranges::find_if(State.Requests,
			[&Request](const FRegisteredRequest& Registered) {
				return Registered.Request.Owner == Request.Owner
					&& Registered.Request.Name == Request.Name;
			});
		if (Found == State.Requests.end() || Found->BuildTypes.empty())
			return std::unexpected(std::string("Shader request has no registered build-type contribution."));
		if (!Request.Members.empty() && (Request.Members != Found->Request.Members
			|| Request.Category != Found->Request.Category))
			return std::unexpected("Shader request does not match the registered declarations.");
		OutTypes = Found->BuildTypes;

		return {};
	}

	FShaderProgramRegistration::FShaderProgramRegistration(
		std::string_view Owner,
		std::string_view Name,
		EShaderRequestEligibility Eligibility,
		std::initializer_list<const FShaderType*> Types)
	{
		FShaderRuntimeRequest Request;
		Request.Category = EShaderRuntimeRequestCategory::FeatureProgram;
		Request.Owner = Owner;
		Request.Name = Name;
		std::vector<const FShaderType*> BuildTypes(Types.begin(), Types.end());
		FShaderOperationResult Error;
		Error = RegisterShaderRuntimeRequest(
			std::move(Request), Eligibility, Registration, BuildTypes);
		requiref(Registration.IsValid(),
			"Shader program registration failed for '{}': {}", Name, std::string(Error.error()));
	}

	auto GetRegisteredShaderRuntimeRequests(EShaderTargetProfile Profile, EShaderRuntimeRequestCategory Category)
		-> std::vector<FShaderRuntimeRequest>
	{
		FRegistry& State = Registry();
		std::lock_guard Lock(State.Mutex);
		std::vector<FShaderRuntimeRequest> Requests;
		for (const auto& Entry : State.Requests)
			if (Entry.Request.Category == Category && IsEligible(Entry.Eligibility, Profile))
				Requests.push_back(Entry.Request);
		std::ranges::sort(Requests, {}, &FShaderRuntimeRequest::Name);
		return Requests;
	}

	auto FreezeShaderRuntimeInventory(
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		std::vector<FShaderRuntimeRequest>& OutRequests) -> FShaderOperationResult
	{
		OutRequests.clear();
		if (!IsValidTarget(TargetPlatform, TargetProfile))
			return std::unexpected(std::string("Shader inventory target is invalid."));
		FRegistry& State = Registry();
		std::lock_guard Lock(State.Mutex);
		if (State.bFrozen)
		{
			if (State.FrozenPlatform != TargetPlatform
				|| State.FrozenProfile != TargetProfile)
				return std::unexpected(std::string("Shader inventory is already frozen for another target."));
			OutRequests = State.FrozenRequests;

			return {};
		}
		struct FIdentifiedRequest
		{
			FXxHash128 Identity;
			FShaderRuntimeRequest Request;
		};
		std::vector<FIdentifiedRequest> Selected;
		std::unordered_set<std::string> SelectedNames;
		for (const FRegisteredRequest& Registered : State.Requests)
		{
			if (!IsEligible(Registered.Eligibility, TargetProfile)) continue;
			if (!SelectedNames.emplace(Registered.Request.Name).second)
				return std::unexpected(std::string("Shader inventory contains an ambiguous request name."));
			FShaderRuntimeRequest Request = Registered.Request;
			Request.TargetPlatform = TargetPlatform;
			Request.TargetProfile = TargetProfile;
			FXxHash128 Identity;
			if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Identity); !Result)
				return Result;
			Selected.push_back({Identity, std::move(Request)});
		}
		std::ranges::sort(Selected, [](const auto& Left, const auto& Right) {
			return std::tie(Left.Identity.HashHigh, Left.Identity.HashLow)
				< std::tie(Right.Identity.HashHigh, Right.Identity.HashLow);
		});
		for (size_t Index = 1; Index < Selected.size(); ++Index)
			if (Selected[Index - 1].Identity == Selected[Index].Identity)
				return std::unexpected(std::string("Shader inventory contains a duplicate identity."));
		State.FrozenPlatform = TargetPlatform;
		State.FrozenProfile = TargetProfile;
		for (auto& Item : Selected)
			State.FrozenRequests.push_back(std::move(Item.Request));
		State.bFrozen = true;
		OutRequests = State.FrozenRequests;

		return {};
	}

#if DURIN_WITH_EDITOR
	auto EncodeShaderCookedLibrary(
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		std::span<const FShaderCookedLibraryRecord> Records,
		FByteBuffer& OutBytes, const FMaterialShaderCodeTable& MaterialCode) -> FShaderOperationResult
	{
		OutBytes.clear();
		if (!IsValidTarget(TargetPlatform, TargetProfile)
			|| Records.empty() || Records.size() > MaximumLibraryRecords || MaterialCode.size() > MaximumLibraryRecords - Records.size())
			return std::unexpected(std::string("Shader library target or record count is invalid."));
		struct FEncodedRecord : FDirectoryRecord
		{
			FSharedByteBuffer Payload;
		};
		std::vector<FEncodedRecord> Encoded;
		auto Stages = MaterialCode;
		Encoded.reserve(Records.size() + Stages.size());
		for (const FShaderCookedLibraryRecord& Record : Records)
		{
			if (Record.Request.TargetPlatform != TargetPlatform
				|| Record.Request.TargetProfile != TargetProfile
				|| Record.ProductionIdentity.IsZero())
				return std::unexpected(std::string("Shader library record target or production identity is invalid."));
			FEncodedRecord Item;
			if (auto Result = BuildShaderRuntimeRequestIdentity(Record.Request, Item.RuntimeIdentity); !Result) return Result;
			const auto Target = TargetForPlatform(TargetPlatform, TargetProfile);
			const auto& Content = Record.Content;
			if (Content.Entries.size() != Record.Request.Members.size() || Content.Resources.size() > Content.Entries.size())
				return std::unexpected("Invalid cooked shader content counts");
			std::map<std::string_view, const FShaderMapEntry*> Entries;
			for (const auto& Entry : Content.Entries)
			{
				if (!Entry.Key.Type || Entry.Key.Factory || Entry.Key.PermutationId != 0
					|| Entry.ResourceIndex >= Content.Resources.size()
					|| !Entries.emplace(Entry.Key.Type->GetName(), &Entry).second)
					return std::unexpected("Invalid or duplicate cooked shader key or resource index");
			}
			// Order the physical table independently and translate every logical reference.
			// Device identity covers target, binary entry, execution, layout and code hash.
			using FResourceKey = std::tuple<EShaderFrequency, std::string_view, FXxHash128>;
			std::map<FResourceKey, uint32> Order;
			for (uint32 I = 0; I < Content.Resources.size(); ++I)
			{
				const auto& Stage = Content.Resources[I];
				if (!Stage || !Order.emplace(FResourceKey{Stage->Frequency, Stage->SourceEntryPoint, Stage.GetShaderIdentity()}, I).second)
					return std::unexpected("Invalid or duplicate shader resource");
			}
			std::vector<FShaderCode> Resources;
			std::vector<uint32> Remap(Content.Resources.size());
			for (const auto& [Key, Index] : Order)
			{
				Remap[Index] = uint32(Resources.size());
				Resources.push_back(Content.Resources[Index]);
			}
			FByteBuffer Payload;
			if (auto Result = ShaderCompiledOutput::EncodeMetadata(Target, Resources, Payload); !Result)
				return Result;
			FByteBuffer WriterBuffer;
			FMemoryWriter Writer(WriterBuffer);
			Writer.WriteInteger<uint32>(FShaderBindingContent::Version);
			Writer.WriteInteger<uint32>(uint32(Entries.size()));
			std::vector<bool> Used(Resources.size());
			for (const auto& Member : Record.Request.Members)
			{
				const auto It = Entries.find(Member.TypeName);
				if (It == Entries.end() || MakeShaderRuntimeRequestMember(*It->second->Key.Type) != Member)
					return std::unexpected("Cooked shader owner does not match request");
				const auto& Entry = *It->second;
				const uint32 Index = Remap[Entry.ResourceIndex];
				if (auto Bound = Entry.Resolve(Resources[Index]); !Bound) return std::unexpected(Bound.error());
				Used[Index] = true;
				Writer.WriteString(Member.TypeName);
				Writer.WriteInteger<uint32>(Index);
				Entry.Bindings.Write(Writer);
			}
			if (std::ranges::contains(Used, false)) return std::unexpected("Unreferenced shader resource");
			Writer.WriteBytes(Payload);
			if (Writer.IsError()) return std::unexpected("Cooked shader content exceeds payload limit");
			Item.Payload = FSharedByteBuffer::Take(std::move(WriterBuffer));
			Item.ProductionIdentity = Record.ProductionIdentity;
			Item.PayloadDigest = FXxHash128::HashBuffer(Item.Payload);
			Item.Size = Item.Payload.size();
			Item.MemberCount =
				static_cast<uint32>(Record.Request.Members.size());
			Encoded.push_back(std::move(Item));
			for (const auto& Stage : Resources)
				Stages.try_emplace(Stage.GetCodeHash(), Stage.GetCode());
		}
		if (Stages.size() > MaximumLibraryRecords - Records.size())
			return std::unexpected("Too many shader code records.");
		for (const auto& [Hash, Code] : Stages)
		{
			if (Code.IsEmpty() || Code.size() > ShaderCompiledOutput::MaximumValueBytes || FXxHash128::HashBuffer(Code) != Hash)
				return std::unexpected(std::string("Invalid shader code."));
			Encoded.push_back({{.RuntimeIdentity = Hash, .ProductionIdentity = Hash, .PayloadDigest = Hash,
				.Size = Code.size(), .MemberCount = 1, .Flags = StageCodeFlag}, Code});
		}
		std::ranges::sort(Encoded, std::less<FXxHash128>{}, &FDirectoryRecord::RuntimeIdentity);
		for (size_t Index = 1; Index < Encoded.size(); ++Index)
			if (Encoded[Index - 1].RuntimeIdentity
				== Encoded[Index].RuntimeIdentity)
				return std::unexpected(std::string("Shader library contains a duplicate runtime identity."));

		uint64 DirectorySize = static_cast<uint64>(Encoded.size())
			* LibraryDirectoryRecordSize;
		uint64 PayloadOffset = 0;
		if (!AlignUp(LibraryHeaderSize + DirectorySize,
			LibraryAlignment, PayloadOffset))
			return std::unexpected(std::string("Shader library directory extent overflowed."));
		uint64 Cursor = PayloadOffset;
		for (FDirectoryRecord& Item : Encoded)
		{
			if (!AlignUp(Cursor, LibraryAlignment, Cursor))
				return std::unexpected(std::string("Shader library payload offset overflowed."));
			Item.Offset = Cursor;
			if (!AddChecked(Cursor, Item.Size, Cursor)
				|| Cursor > MaximumLibraryBytes)
				return std::unexpected(std::string("Shader library exceeds its byte bound."));
		}

		FXxHash128Builder InventoryBuilder;
		for (const auto& Item : Encoded)
			InventoryBuilder.UpdateValue(Item.RuntimeIdentity);
		const FXxHash128 InventoryDigest = InventoryBuilder.Finalize();

		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Writer.WriteInteger<uint32>(LibraryMagic);
		Writer.WriteInteger<uint32>(LibrarySchemaVersion);
		Writer.WriteInteger<uint32>(BinaryFormatMarker);
		Writer.WriteInteger(static_cast<uint32>(TargetPlatform));
		Writer.WriteInteger(static_cast<uint32>(TargetProfile));
		Writer.WriteInteger<uint32>(LibraryHeaderSize);
		Writer.WriteInteger<uint32>(LibraryDirectoryRecordSize);
		Writer.WriteInteger<uint32>(static_cast<uint32>(Encoded.size()));
		Writer.WriteInteger<uint32>(0);
		Writer.WriteInteger<uint64>(LibraryHeaderSize);
		Writer.WriteInteger<uint64>(DirectorySize);
		Writer.WriteInteger<uint64>(PayloadOffset);
		Writer.WriteInteger<uint64>(Cursor - PayloadOffset);
		Writer.WriteInteger<uint64>(Cursor);
		WriteHash(Writer, InventoryDigest);
		WriteHash(Writer, {});
		for (const auto& Item : Encoded)
		{
			WriteHash(Writer, Item.RuntimeIdentity);
			WriteHash(Writer, Item.ProductionIdentity);
			WriteHash(Writer, Item.PayloadDigest);
			Writer.WriteInteger<uint64>(Item.Offset);
			Writer.WriteInteger<uint64>(Item.Size);
			Writer.WriteInteger<uint32>(Item.MemberCount);
			Writer.WriteInteger<uint32>(Item.Flags);
			Writer.WriteInteger<uint64>(0);
		}
		FByteBuffer Candidate = std::move(WriterStorage);
		const FXxHash128 DirectoryDigest = HashDirectory(FByteView(Candidate).first(LibraryHeaderSize), FByteView(Candidate).subspan(LibraryHeaderSize));
		Candidate.resize(static_cast<size_t>(Cursor));
		for (const auto& Item : Encoded)
			std::ranges::copy(Item.Payload,
				Candidate.begin() + static_cast<size_t>(Item.Offset));
		for (size_t Index = 0; Index < sizeof(uint64); ++Index)
		{
			Candidate[DirectoryDigestOffset + Index] = static_cast<std::byte>(
				(DirectoryDigest.HashLow >> (Index * 8)) & 0xff);
			Candidate[DirectoryDigestOffset + 8 + Index] = static_cast<std::byte>(
				(DirectoryDigest.HashHigh >> (Index * 8)) & 0xff);
		}
		OutBytes = std::move(Candidate);

		return {};
	}
#endif

	auto FShaderCookedLibrary::Open(
		const std::filesystem::path& Path,
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		std::span<const FShaderRuntimeRequest> RequiredRequests,
		FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult
	{
		OutLibrary = {};
		auto Handle = IPlatformFile::GetPlatformPhysical().OpenRead(Path,
			IPlatformFile::EOpenReadFlags::AllowDelete | IPlatformFile::EOpenReadFlags::AllowWrite);
		if (!Handle) return std::unexpected(Handle.error().GetMessage());
		auto Candidate = std::make_shared<FState>();
		Candidate->Size = static_cast<uint64>((*Handle)->Size());
		Candidate->File = std::move(*Handle);
		return OpenDirectory(std::move(Candidate), TargetPlatform, TargetProfile, RequiredRequests, OutLibrary);
	}

	auto FShaderCookedLibrary::OpenDirectory(std::shared_ptr<FState> Candidate,
		EShaderTargetPlatform TargetPlatform, EShaderTargetProfile TargetProfile,
		std::span<const FShaderRuntimeRequest> RequiredRequests,
		FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult
	{
		std::array<std::byte, LibraryHeaderSize> Header;
		if (Candidate->Size < LibraryHeaderSize || Candidate->Size > MaximumLibraryBytes
			|| !Candidate->Read(0, Header))
			return std::unexpected(std::string("Shader library header is unavailable."));
		FMemoryReader Reader(Header);
		uint32 Platform = 0;
		uint32 Profile = 0;
		uint32 HeaderSize = 0;
		uint32 DirectoryRecordSize = 0;
		uint32 RecordCount = 0;
		uint32 Reserved = 0;
		uint64 DirectoryOffset = 0;
		uint64 DirectorySize = 0;
		uint64 PayloadOffset = 0;
		uint64 PayloadSize = 0;
		uint64 FileSize = 0;
		FXxHash128 InventoryDigest;
		FXxHash128 DirectoryDigest;
		uint32 Magic = 0, Schema = 0, Marker = 0;
		if (!Reader.ReadInteger<uint32>(Magic) || !Reader.ReadInteger<uint32>(Schema)
			|| !Reader.ReadInteger<uint32>(Marker)
			|| Magic != LibraryMagic || Schema != LibrarySchemaVersion
			|| Marker != BinaryFormatMarker
			|| !Reader.ReadInteger<uint32>(Platform) || !Reader.ReadInteger<uint32>(Profile)
			|| !Reader.ReadInteger<uint32>(HeaderSize)
			|| !Reader.ReadInteger<uint32>(DirectoryRecordSize)
			|| !Reader.ReadInteger<uint32>(RecordCount) || !Reader.ReadInteger<uint32>(Reserved)
			|| !Reader.ReadInteger<uint64>(DirectoryOffset) || !Reader.ReadInteger<uint64>(DirectorySize)
			|| !Reader.ReadInteger<uint64>(PayloadOffset) || !Reader.ReadInteger<uint64>(PayloadSize)
			|| !Reader.ReadInteger<uint64>(FileSize) || !ReadHash(Reader, InventoryDigest)
			|| !ReadHash(Reader, DirectoryDigest)
			|| Reserved != 0 || HeaderSize != LibraryHeaderSize
			|| DirectoryRecordSize != LibraryDirectoryRecordSize
			|| RecordCount == 0 || RecordCount > MaximumLibraryRecords
			|| Platform != static_cast<uint32>(TargetPlatform)
			|| Profile != static_cast<uint32>(TargetProfile)
			|| !IsValidTarget(TargetPlatform, TargetProfile)
			|| DirectoryOffset != LibraryHeaderSize
			|| DirectorySize != static_cast<uint64>(RecordCount)
				* LibraryDirectoryRecordSize
			|| PayloadOffset % LibraryAlignment != 0
			|| FileSize != Candidate->Size
			|| LibraryHeaderSize + DirectorySize > PayloadOffset
			|| PayloadOffset > FileSize || PayloadSize != FileSize - PayloadOffset)
			return std::unexpected(std::string("Shader library header is incompatible or corrupt; re-cook the shader library."));

		Candidate->Target = TargetForPlatform(TargetPlatform, TargetProfile);
		FByteBuffer Directory(static_cast<size_t>(DirectorySize));
		if (!Candidate->Read(DirectoryOffset, Directory))
			return std::unexpected(std::string("Shader library directory is unavailable."));
		if (HashDirectory(Header, Directory) != DirectoryDigest)
			return std::unexpected(std::string("Shader library directory digest is invalid."));
		FMemoryReader DirectoryReader(Directory);
		Candidate->Directory.reserve(RecordCount);
		FXxHash128Builder InventoryBuilder;
		uint64 PreviousEnd = PayloadOffset;
		for (uint32 Index = 0; Index < RecordCount; ++Index)
		{
			FDirectoryRecord Entry;
			uint64 Reserved64 = 0;
			if (!ReadHash(DirectoryReader, Entry.RuntimeIdentity)
				|| !ReadHash(DirectoryReader, Entry.ProductionIdentity)
				|| !ReadHash(DirectoryReader, Entry.PayloadDigest)
				|| !DirectoryReader.ReadInteger<uint64>(Entry.Offset) || !DirectoryReader.ReadInteger<uint64>(Entry.Size)
				|| !DirectoryReader.ReadInteger<uint32>(Entry.MemberCount)
				|| !DirectoryReader.ReadInteger<uint32>(Entry.Flags) || !DirectoryReader.ReadInteger<uint64>(Reserved64)
				|| Entry.RuntimeIdentity.IsZero()
				|| Entry.ProductionIdentity.IsZero()
				|| Entry.PayloadDigest.IsZero()
				|| Entry.MemberCount == 0 || Entry.MemberCount > 32
				|| (Entry.Flags & ~StageCodeFlag) != 0 || Reserved64 != 0
				|| Entry.Offset % LibraryAlignment != 0
				|| Entry.Offset < PreviousEnd
				|| Entry.Size == 0
				|| Entry.Size > ShaderCompiledOutput::MaximumValueBytes
				|| Entry.Offset > FileSize || Entry.Size > FileSize - Entry.Offset)
				return std::unexpected(std::string("Shader library directory record is invalid."));
			if (!Candidate->Directory.empty())
			{
				const FDirectoryRecord& Previous = Candidate->Directory.back();
				if (!(std::tie(Previous.RuntimeIdentity.HashHigh,
					Previous.RuntimeIdentity.HashLow)
					< std::tie(Entry.RuntimeIdentity.HashHigh,
						Entry.RuntimeIdentity.HashLow)))
					return std::unexpected(std::string("Shader library directory is unsorted or duplicated."));
			}
			InventoryBuilder.UpdateValue(Entry.RuntimeIdentity);
			PreviousEnd = Entry.Offset + Entry.Size;
			if (Entry.Flags == StageCodeFlag)
			{
				if (Entry.MemberCount != 1 || Entry.RuntimeIdentity != Entry.PayloadDigest
					|| Entry.ProductionIdentity != Entry.RuntimeIdentity)
					return std::unexpected(std::string("Corrupt shader code record."));
			}
			Candidate->Directory.push_back(std::move(Entry));
		}
		if (DirectoryReader.GetRemainingPayloadBytes() != 0
			|| InventoryBuilder.Finalize() != InventoryDigest
			|| PreviousEnd != FileSize)
			return std::unexpected(std::string("Shader library extent or inventory digest is invalid."));

		for (const FShaderRuntimeRequest& Request : RequiredRequests)
		{
			FXxHash128 Identity;
			if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Identity); !Result)
				return Result;
			const auto* Found = Candidate->Find(Identity);
			if (!Found || Found->Flags != 0 || Found->MemberCount != Request.Members.size())
				return std::unexpected(std::string("Shader library is missing a required runtime request."));
		}
		OutLibrary.State = std::move(Candidate);

		return {};
	}

	auto FShaderCookedLibrary::GetTarget() const -> FShaderTargetIdentity
	{
		return State ? State->Target : FShaderTargetIdentity{};
	}

	auto FShaderCookedLibrary::LoadContent(const FShaderRuntimeRequest& Request,
		std::span<const FShaderType* const> Types, FShaderMapBuildContent& OutContent) const -> FShaderOperationResult
	{
		OutContent = {};
		if (!State) return std::unexpected(std::string("Shader library is not open."));
		FXxHash128 Identity;
		if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Identity); !Result)
			return Result;
		const auto* Found = State->Find(Identity);
		if (!Found || Found->Flags != 0
			|| Found->MemberCount != Request.Members.size())
			return std::unexpected(std::string("Shader library request is unavailable."));
		std::string Error;
		const auto Payload = State->LoadPayload(*Found, &Error);
		if (Payload.IsEmpty())
			return std::unexpected(std::move(Error));
		FMemoryReader Reader(Payload.GetBytes());
		uint32 Version, Count;
		if (!Reader.ReadInteger<uint32>(Version) || Version != FShaderBindingContent::Version
			|| !Reader.ReadInteger<uint32>(Count) || Count != Request.Members.size() || Types.size() != Count)
			return std::unexpected("Incompatible shader map content");
		std::map<std::string_view, const FShaderType*> Owners;
		for (const auto* Type : Types)
			if (!Type || !Owners.emplace(Type->GetName(), Type).second)
				return std::unexpected("Invalid or duplicate cooked shader type");
		FShaderMapBuildContent Candidate;
		for (const auto& Member : Request.Members)
		{
			std::string Name;
			uint32 Resource;
			if (!Reader.ReadString(Name, 512) || Name != Member.TypeName || !Reader.ReadInteger<uint32>(Resource))
				return std::unexpected("Invalid cooked shader key or resource reference");
			const auto Owner = Owners.find(Name);
			if (Owner == Owners.end() || MakeShaderRuntimeRequestMember(*Owner->second) != Member)
				return std::unexpected("Cooked shader declaration does not match registration");
			auto Content = FShaderBindingContent::Read(Reader, Member.ParameterSchemaIdentity);
			if (!Content) return std::unexpected(Content.error());
			Candidate.Entries.push_back({{Owner->second}, Resource, std::move(*Content)});
		}
		if (auto Result = ShaderCompiledOutput::DecodeMetadata(Payload.GetBytes().last(Reader.GetRemainingPayloadBytes()),
			State->Target, Candidate.Resources); !Result) return Result;
		std::vector<bool> Used(Candidate.Resources.size());
		for (const auto& Entry : Candidate.Entries)
		{
			if (Entry.ResourceIndex >= Candidate.Resources.size())
				return std::unexpected("Invalid cooked shader resource index");
			Used[Entry.ResourceIndex] = true;
			const auto& Stage = Candidate.Resources[Entry.ResourceIndex];
			if (Entry.Key.Type->GetFrequency() != Stage->Frequency || Entry.Key.Type->GetEntryPoint() != Stage->SourceEntryPoint)
				return std::unexpected("Incompatible cooked shader resource");
			if (auto Match = Entry.Bindings.MatchDescriptors(Stage->Descriptors); !Match) return std::unexpected(Match.error());
		}
		if (std::ranges::contains(Used, false)) return std::unexpected("Unreferenced cooked shader resource");
		for (const auto& Resource : Candidate.Resources)
			if (!ContainsShaderCode(Resource.GetCodeHash())) return std::unexpected("Missing cooked stage code");
		OutContent = std::move(Candidate);
		return {};
	}

	auto FShaderCookedLibrary::LoadShaderCode(FXxHash128 Hash, std::string* OutError) const -> FSharedByteBuffer
	{
		const auto* Found = State ? State->Find(Hash) : nullptr;
		if (!Found || Found->Flags != StageCodeFlag)
		{
			if (OutError) *OutError = std::format("Missing cooked shader stage {}.", Hash.ToString());
			return {};
		}
		if (OutError) OutError->clear();
		return State->LoadPayload(*Found, OutError);
	}

	auto FShaderCookedLibrary::ContainsShaderCode(FXxHash128 Hash) const -> bool
	{
		const auto* Found = State ? State->Find(Hash) : nullptr;
		return Found && Found->Flags == StageCodeFlag;
	}
}
