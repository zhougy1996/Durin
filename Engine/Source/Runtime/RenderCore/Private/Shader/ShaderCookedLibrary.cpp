#include "Shader/ShaderCookedLibrary.h"

#include "Hash/XxHash.h"
#include "HAL/PlatformFile.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/MemoryArchive.h"
#include "Shader/Shader.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderLibraryMetadata.h"
#include "ShaderFormat.h"
#include "VertexFactory.h"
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
		constexpr uint32 LibraryHeaderSize = 60;
		constexpr uint64 LibraryAlignment = 16;
		constexpr uint32 MaximumLibraryRecords = 65'536;
		constexpr uint32 MaximumAssociations = 4 * 1024 * 1024;
		constexpr uint64 MaximumLibraryBytes = 4ull * 1024ull * 1024ull * 1024ull;
		constexpr uint64 DirectoryDigestOffset = 44;

		struct FRegisteredRequest
		{
			uint64 Handle = 0;
			FShaderRuntimeRequest Request;
			std::vector<const FShaderType*> BuildTypes;
			EShaderRequestEligibility Eligibility =
				EShaderRequestEligibility::GameAndEditor;
		};

		struct FPayloadRange
		{
			uint64 Offset, Size;
		};

		struct FRequestEntry
		{
			FPayloadRange Range;
			FXxHash128 Production, Digest;
		};

		auto DirectoryBytes(uint64 Requests, uint64 Resources, uint64 Codes, uint64 Associations) -> uint64
		{
			return 64 * Requests + 32 * (Resources + Codes + Associations);
		}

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

		// All file extents are bounded to 4 GiB before alignment.
		constexpr auto PayloadStart(uint64 End) -> uint64
		{
			return (End + LibraryAlignment - 1) & ~(LibraryAlignment - 1);
		}

		auto HashDirectory(FByteView Header, FByteView Directory) -> FXxHash128
		{
			FXxHash128Builder Builder;
			Builder.Update(Header.first(DirectoryDigestOffset));
			constexpr std::array<std::byte, 16> Zeros{};
			Builder.Update(Zeros);
			Builder.Update(Directory);
			return Builder.Finalize();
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

		auto LoadPayload(FPayloadRange Range, FXxHash128 Digest, std::string* Error = nullptr) const -> FSharedByteBuffer
		{
			FByteBuffer Bytes(static_cast<size_t>(Range.Size));
			if (!Read(Range.Offset, Bytes) || FXxHash128::HashBuffer(Bytes) != Digest)
			{
				if (Error) *Error = std::format("Missing or corrupt shader payload {}.", Digest.ToString());
				return {};
			}
			return FSharedByteBuffer::Take(std::move(Bytes));
		}

#if DURIN_WITH_EDITOR
		std::multimap<FXxHash128, FXxHash128> Associations;
#endif
		std::map<FXxHash128, FRequestEntry> Requests;
		std::map<FXxHash128, FPayloadRange> Resources, Codes;
		// Transfer retains the original verified payload. Runtime keeps only decoded stages.
		auto ReadResource(FXxHash128 Hash, uint32 MaxDescriptors, std::vector<FShaderCode>& Stages) const
			-> std::expected<FSharedByteBuffer, std::string>
		{
			const auto It = Resources.find(Hash);
			if (It == Resources.end()) return std::unexpected("Missing shader resource");
			auto Payload = LoadPayload(It->second, Hash);
			if (Payload.IsEmpty()) return std::unexpected("Corrupt shader resource");
			FMemoryReader Reader(Payload.GetBytes());
			if (auto Result = ShaderCompiledOutput::DecodeMetadata(Reader, Target, Stages, MaxDescriptors); !Result)
				return std::unexpected(std::move(Result.error()));
			if (!Reader.IsAtEnd()) return std::unexpected("Trailing shader resource data");
			for (const auto& Stage : Stages)
				if (!Codes.contains(Stage.GetCodeHash())) return std::unexpected("Missing shader code");
			return Payload;
		}

		mutable std::mutex ResourceMutex;
		mutable std::map<FXxHash128, std::weak_ptr<FShaderMapResource>> Loaded;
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
	auto FShaderMapBase::SaveArchive(FMemoryWriter& Writer, FShaderMapResourceCode& Code,
		const FShaderRuntimeRequest* Request) const -> FShaderOperationResult
	{
		if (!Resource) return std::unexpected("Missing shader map resource");
		// Pointer order and job completion order must not affect cooked bytes.
		using FNameKey = std::tuple<std::string_view, uint32, std::string_view>;
		std::map<FNameKey, const FShader*> Entries;
		auto Gather = [&](const FShaderMapContent& Domain, std::string_view Factory) {
			for (const auto& [Key, Shader] : Domain.Shaders)
				if (!Entries.emplace(FNameKey{Key.first->GetName(), Key.second, Factory}, Shader.get()).second)
					return false;
			return true;
		};
		if (!Gather(Content, {})) return std::unexpected("Duplicate shader type name");
		for (const auto& [Factory, Domain] : MeshShaderMaps)
			if (!Gather(Domain, Factory->GetName())) return std::unexpected("Duplicate mesh shader key");
		if (Entries.empty() || Entries.size() > ShaderCompiledOutput::MaximumMapShaders
			|| (Request && Entries.size() != Request->Members.size()))
			return std::unexpected("Invalid shader map inventory");

		const auto Stages = Resource->GetStages();
		// Different logical type names can enumerate the same physical set in different orders.
		std::vector<uint32> Slots;
		std::vector<uint32> Remap(Stages.size(), INDEX_NONE_U32);
		for (const auto& [Key, Shader] : Entries)
		{
			const auto Slot = Shader->GetResourceIndex();
			if (Remap[Slot] == INDEX_NONE_U32)
			{
				Remap[Slot] = 0;
				Slots.push_back(Slot);
			}
		}
		if (Slots.size() != Stages.size()) return std::unexpected("Unreferenced shader resource");
		std::ranges::sort(Slots, [&](uint32 A, uint32 B) {
			const auto& Left = Stages[A];
			const auto& Right = Stages[B];
			if (Left.GetShaderIdentity() != Right.GetShaderIdentity()) return Left.GetShaderIdentity() < Right.GetShaderIdentity();
			return std::tie(Left->SourceEntryPoint, Left->DebugName) < std::tie(Right->SourceEntryPoint, Right->DebugName);
		});
		std::vector<FShaderCode> Ordered;
		Ordered.reserve(Slots.size());
		for (uint32 Slot : Slots)
		{
			Remap[Slot] = uint32(Ordered.size());
			Ordered.push_back(Stages[Slot]);
		}
		FByteBuffer Metadata;
		FMemoryWriter StageWriter(Metadata);
		if (auto Result = ShaderCompiledOutput::EncodeMetadata(Ordered.front().GetTarget(), Ordered, StageWriter); !Result)
			return Result;
		Code.Hash = FXxHash128::HashBuffer(Metadata);
		Code.Metadata = FSharedByteBuffer::Take(std::move(Metadata));
		Code.Resource = Resource;
		Writer.WriteHash128(Code.Hash);
		Writer.WriteInteger<uint32>(FShaderBindingContent::Version);
		Writer.WriteInteger<uint32>(uint32(Entries.size()));
		size_t Index = 0;
		for (const auto& [Key, Shader] : Entries)
		{
			const auto& [Name, Permutation, Factory] = Key;
			if (Name.size() > 512 || Factory.size() > 512 || (Request && (Permutation || !Factory.empty()
				|| MakeShaderRuntimeRequestMember(*Shader->GetType()) != Request->Members[Index])))
				return std::unexpected("Shader map does not match the cooked inventory");
			Writer.WriteString(Name);
			Writer.WriteInteger<uint32>(Permutation);
			Writer.WriteString(Factory);
			Writer.WriteInteger<uint32>(Remap[Shader->GetResourceIndex()]);
			const auto& Bindings = Shader->ArchiveBindings;
			if (Bindings.MemberIndices.size() != Stages[Shader->GetResourceIndex()]->Descriptors.size())
				return std::unexpected("Incomplete shader archive bindings");
			Writer.WriteHash128(Bindings.SchemaIdentity);
			for (uint32 Rank : Bindings.MemberIndices) Writer.WriteInteger<uint32>(Rank);
			++Index;
		}
		if (Writer.IsError() || Writer.Tell() > ShaderCompiledOutput::MaximumValueBytes)
			return std::unexpected("Shader map archive exceeds its size limit");
		return {};
	}

	struct FShaderLibraryCooker::FArchiveData
	{
		struct FRequest
		{
			FXxHash128 Production, Digest;
			FSharedByteBuffer Payload;
		};
		std::map<FXxHash128, FRequest> Requests;
		std::map<FXxHash128, FSharedByteBuffer> Resources, Codes;
		std::set<std::pair<FXxHash128, FXxHash128>> Associations;
		FShaderCookedLibrary History;
		uint64 Bytes = 0;

		auto Reserve(uint64 Size) -> bool
		{
			if (!Size || Size > ShaderCompiledOutput::MaximumValueBytes || Size > MaximumLibraryBytes - Bytes) return false;
			Bytes += Size;
			return true;
		}

		auto Add(auto& Table, FXxHash128 Hash, const FSharedByteBuffer& Value) -> FShaderOperationResult
		{
			if (auto It = Table.find(Hash); It != Table.end())
			{
				if (It->second.size() != Value.size() || (It->second.data() != Value.data() && !std::ranges::equal(It->second, Value)))
					return std::unexpected("Conflicting shader payloads with the same hash");
				return {};
			}
			if (Hash.IsZero() || !Reserve(Value.size())) return std::unexpected("Invalid shader payload or archive budget exceeded");
			Table.emplace(Hash, Value);
			return {};
		}
	};

	namespace
	{
		thread_local FShaderLibraryCooker* ActiveCooker = nullptr;
	}

	FShaderLibraryCooker::FShaderLibraryCooker(EShaderTargetPlatform InPlatform, EShaderTargetProfile InProfile)
		: Data(std::make_unique<FArchiveData>()), Platform(InPlatform), Profile(InProfile)
		, Previous(std::exchange(ActiveCooker, this)) {}

	FShaderLibraryCooker::~FShaderLibraryCooker()
	{
		check(ActiveCooker == this);
		ActiveCooker = Previous;
	}

	auto FShaderMapResourceCode::ReadReference(FByteView Archive) -> FShaderOperationResult
	{
		FMemoryReader Reader(Archive);
		*this = {};
		if (!Reader.ReadHash128(Hash) || Hash.IsZero()) return std::unexpected("Missing shader resource hash");
		return {};
	}

	auto FShaderLibraryCooker::Register(const FShaderMapResourceCode& Code) -> FShaderOperationResult
	{
		if (!Code.Resource)
		{
			auto Source = GetCookedShaderLibrary();
			if (!Source) return std::unexpected(std::move(Source.error()));
			return Import(*Source, Code.Hash);
		}
		if (Code.Resource->GetStage(0).GetTarget() != TargetForPlatform(Platform, Profile))
			return std::unexpected("Wrong shader resource target");
		for (const auto& Stage : Code.Resource->GetStages())
			if (auto Result = Data->Add(Data->Codes, Stage.GetCodeHash(), Stage.GetCode()); !Result) return Result;
		return Data->Add(Data->Resources, Code.Hash, Code.Metadata);
	}

	auto FShaderLibraryCooker::AddShaderCode(std::string_view Package, std::span<const FShaderMapResourceCode> Maps)
		-> FShaderOperationResult
	{
		if (!ActiveCooker || Package.empty()) return std::unexpected("Saving shader references requires a package and an active shader library");
		const auto Asset = FXxHash128::HashBuffer(Package);
		for (const auto& Code : Maps)
		{
			if (auto Result = ActiveCooker->Register(Code); !Result) return Result;
			ActiveCooker->Data->Associations.emplace(Asset, Code.Hash);
		}
		return {};
	}

	auto FShaderLibraryCooker::AddShaderMap(const FShaderRuntimeRequest& Request, FXxHash128 Production,
		const FShaderMapBase& Map) -> FShaderOperationResult
	{
		if (!ActiveCooker || Request.TargetPlatform != ActiveCooker->Platform
			|| Request.TargetProfile != ActiveCooker->Profile || Production.IsZero())
			return std::unexpected("Missing shader session or incompatible native shader request");
		auto& Archive = *ActiveCooker->Data;
		FXxHash128 Key;
		if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Key); !Result) return Result;
		if (Archive.Requests.contains(Key)) return std::unexpected("Duplicate shader request");
		FByteBuffer Bytes;
		FMemoryWriter Writer(Bytes);
		FShaderMapResourceCode Code;
		if (auto Result = Map.SaveArchive(Writer, Code, &Request); !Result) return Result;
		if (auto Result = ActiveCooker->Register(Code); !Result) return Result;
		if (!Archive.Reserve(Bytes.size())) return std::unexpected("Shader archive budget exceeded");
		Archive.Requests.emplace(Key, FArchiveData::FRequest{Production, FXxHash128::HashBuffer(Bytes),
			FSharedByteBuffer::Take(std::move(Bytes))});
		return {};
	}

	auto FShaderLibraryCooker::Import(const FShaderCookedLibrary& Library, FXxHash128 Hash) -> FShaderOperationResult
	{
		if (!Library.State || Library.GetTarget() != TargetForPlatform(Platform, Profile))
			return std::unexpected("Wrong source library target");
		if (Data->Resources.contains(Hash)) return {};
		std::vector<FShaderCode> Stages;
		auto Payload = Library.State->ReadResource(Hash, INDEX_NONE_U32, Stages);
		if (!Payload) return std::unexpected(std::move(Payload.error()));
		for (const auto& Stage : Stages)
		{
			const auto Key = Stage.GetCodeHash();
			if (!Data->Codes.contains(Key))
			{
				auto Code = Library.LoadShaderCode(Key);
				if (Code.IsEmpty()) return std::unexpected("Missing or corrupt shader code");
				if (auto Result = Data->Add(Data->Codes, Key, Code); !Result) return Result;
			}
			if (!ShaderFormat::ResolveSharedShaderCode(Stage, Data->Codes.at(Key)))
				return std::unexpected("Invalid imported shader stage");
		}
		return Data->Add(Data->Resources, Hash, *Payload);
	}

	auto FShaderLibraryCooker::OpenPrevious(const std::filesystem::path& ContentRoot, FXxHash128 Digest,
		const std::function<bool()>& IsCancelled) -> bool
	{
		FShaderCookedLibrary Source;
		if (!FShaderCookedLibrary::Open(ContentRoot / ShaderCookedLibraryRelativePath, Platform, Profile, {}, Source))
			return false;
		// Pin the generation identified by the manifest before admitting any package hits.
		FXxHash128Builder Hash;
		FByteBuffer Block(1024 * 1024);
		for (uint64 Offset = 0; Offset < Source.State->Size; Offset += Block.size())
		{
			if (IsCancelled && IsCancelled()) return false;
			const auto Chunk = std::span(Block).first(std::min<uint64>(Block.size(), Source.State->Size - Offset));
			if (!Source.State->Read(Offset, Chunk)) return false;
			Hash.Update(Chunk);
		}
		if (Hash.Finalize() != Digest) return false;
		Data->History = std::move(Source);
		return true;
	}

	auto FShaderLibraryCooker::FinishPopulate(std::span<const std::string_view> ReusedPackages,
		const std::function<bool()>& IsCancelled) -> FShaderCompletion
	{
		auto Source = std::exchange(Data->History, {});
		if (IsCancelled && IsCancelled()) return FShaderCompletion::Canceled();
		if (!Source.IsOpen() && !ReusedPackages.empty()) return FShaderCompletion::Failure("No prior shader library for reused packages");
		for (auto Package : ReusedPackages)
		{
			if (IsCancelled && IsCancelled()) return FShaderCompletion::Canceled();
			const auto Asset = FXxHash128::HashBuffer(Package);
			auto [It, End] = Source.State->Associations.equal_range(Asset);
			for (; It != End; ++It)
			{
				if (auto Result = Import(Source, It->second); !Result) return Result;
				Data->Associations.emplace(Asset, It->second);
			}
		}
		return {};
	}

	auto FShaderLibraryCooker::Save(FByteBuffer& OutBytes, uint64 MaxBytes) const -> FShaderOperationResult
	{
		const uint64 Limit = std::min(MaxBytes, MaximumLibraryBytes);
		const auto& Requests = Data->Requests;
		const auto& Resources = Data->Resources;
		const auto& Codes = Data->Codes;
		const uint64 Count = Requests.size() + Resources.size() + Codes.size();
		if (!IsValidTarget(Platform, Profile) || Count > MaximumLibraryRecords || Data->Associations.size() > MaximumAssociations)
			return std::unexpected("Invalid shader library target or record count");
		const uint64 IndexSize = DirectoryBytes(Requests.size(), Resources.size(), Codes.size(), Data->Associations.size());
		const uint64 Minimum = LibraryHeaderSize + IndexSize + Data->Bytes;
		if (Minimum > Limit) return std::unexpected("Shader library exceeds output budget");

		// Fill the directory in place as each payload is appended once.
		FByteBuffer Bytes;
		FMemoryWriter Writer(Bytes);
		Writer.Reserve(std::min(Limit, Minimum + Count * (LibraryAlignment - 1)));
		Writer.WriteZeros(LibraryHeaderSize + IndexSize);
		Writer.Seek(LibraryHeaderSize);
		auto Record = [&](FXxHash128 Key, const FSharedByteBuffer& Payload) {
			const auto Offset = PayloadStart(Bytes.size());
			if (Offset + Payload.size() > Limit) return false;
			Writer.WriteHash128(Key);
			Writer.WriteInteger<uint64>(Offset);
			Writer.WriteInteger<uint64>(Payload.size());
			Bytes.resize(Offset);
			Bytes.insert(Bytes.end(), Payload.begin(), Payload.end());
			return true;
		};
		for (const auto& [Key, Request] : Requests)
		{
			if (!Record(Key, Request.Payload)) return std::unexpected("Shader library exceeds output budget");
			Writer.WriteHash128(Request.Production);
			Writer.WriteHash128(Request.Digest);
		}
		for (const auto* Table : {&Resources, &Codes})
			for (const auto& [Key, Payload] : *Table)
				if (!Record(Key, Payload)) return std::unexpected("Shader library exceeds output budget");
		for (const auto& [Asset, Resource] : Data->Associations)
		{
			Writer.WriteHash128(Asset);
			Writer.WriteHash128(Resource);
		}
		if (Writer.IsError() || Writer.Tell() != LibraryHeaderSize + IndexSize)
			return std::unexpected("Failed to write shader directory");

		Writer.Seek(0);
		for (uint32 Value : {LibraryMagic, LibrarySchemaVersion, uint32(BinaryFormatMarker), uint32(Platform), uint32(Profile),
			uint32(Requests.size()), uint32(Resources.size()), uint32(Codes.size()), uint32(Data->Associations.size())})
			Writer.WriteInteger<uint32>(Value);
		Writer.WriteInteger<uint64>(Bytes.size());
		Writer.WriteHash128(HashDirectory(Bytes, FByteView(Bytes).subspan(LibraryHeaderSize, IndexSize)));
		if (Writer.IsError() || Writer.Tell() != LibraryHeaderSize) return std::unexpected("Invalid shader library header");
		OutBytes = std::move(Bytes);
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
		uint32 Magic, Schema, Marker, Platform, Profile, Requests, Resources, Codes, Associations;
		uint64 FileSize;
		FXxHash128 Digest;
		if (!Reader.ReadInteger(Magic) || Magic != LibraryMagic || !Reader.ReadInteger(Schema) || Schema != LibrarySchemaVersion
			|| !Reader.ReadInteger(Marker) || Marker != BinaryFormatMarker
			|| !Reader.ReadInteger(Platform) || Platform != uint32(TargetPlatform)
			|| !Reader.ReadInteger(Profile) || Profile != uint32(TargetProfile) || !IsValidTarget(TargetPlatform, TargetProfile)
			|| !Reader.ReadInteger(Requests) || !Reader.ReadInteger(Resources) || !Reader.ReadInteger(Codes)
			|| !Reader.ReadInteger(Associations) || Associations > MaximumAssociations
			|| uint64(Requests) + Resources + Codes > MaximumLibraryRecords
			|| !Reader.ReadInteger(FileSize) || FileSize != Candidate->Size || !Reader.ReadHash128(Digest))
			return std::unexpected("Incompatible shader library header. Recook the library.");

		Candidate->Target = TargetForPlatform(TargetPlatform, TargetProfile);
		const uint64 IndexSize = DirectoryBytes(Requests, Resources, Codes, Associations);
		uint64 End = LibraryHeaderSize + IndexSize;
		if (End > FileSize) return std::unexpected("Truncated shader directory");
		FByteBuffer Directory(IndexSize);
		if ((!Directory.empty() && !Candidate->Read(LibraryHeaderSize, Directory))
			|| HashDirectory(Header, Directory) != Digest) return std::unexpected("Corrupt shader directory");
		FMemoryReader Index(Directory);
		auto ReadRange = [&](FXxHash128& Key, FPayloadRange& Range) {
			if (!Index.ReadHash128(Key) || Key.IsZero() || !Index.ReadInteger(Range.Offset) || !Index.ReadInteger(Range.Size)
				|| Range.Offset != PayloadStart(End)
				|| !Range.Size || Range.Size > ShaderCompiledOutput::MaximumValueBytes
				|| Range.Offset > FileSize || Range.Size > FileSize - Range.Offset) return false;
			End = Range.Offset + Range.Size;
			return true;
		};
		for (uint32 I = 0; I < Requests; ++I)
		{
			FXxHash128 Key;
			FRequestEntry Entry;
			if (!ReadRange(Key, Entry.Range) || (!Candidate->Requests.empty() && !(Candidate->Requests.rbegin()->first < Key))
				|| !Index.ReadHash128(Entry.Production) || Entry.Production.IsZero()
				|| !Index.ReadHash128(Entry.Digest) || Entry.Digest.IsZero()) return std::unexpected("Invalid shader request record");
			Candidate->Requests.emplace_hint(Candidate->Requests.end(), Key, Entry);
		}
		auto ReadTable = [&](auto& Table, uint32 Count) {
			for (uint32 I = 0; I < Count; ++I)
			{
				FXxHash128 Key;
				FPayloadRange Range;
				if (!ReadRange(Key, Range) || (!Table.empty() && !(Table.rbegin()->first < Key))) return false;
				Table.emplace_hint(Table.end(), Key, Range);
			}
			return true;
		};
		if (!ReadTable(Candidate->Resources, Resources) || !ReadTable(Candidate->Codes, Codes)
			|| End != FileSize) return std::unexpected("Invalid shader resource or code directory");
#if DURIN_WITH_EDITOR
		for (uint32 I = 0; I < Associations; ++I)
		{
			FXxHash128 Asset, Resource;
			if (!Index.ReadHash128(Asset) || !Index.ReadHash128(Resource) || !Candidate->Resources.contains(Resource))
				return std::unexpected("Invalid shader asset association");
			Candidate->Associations.emplace_hint(Candidate->Associations.end(), Asset, Resource);
		}
#endif

		for (const FShaderRuntimeRequest& Request : RequiredRequests)
		{
			FXxHash128 Identity;
			if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Identity); !Result)
				return Result;
			if (!Candidate->Requests.contains(Identity))
				return std::unexpected(std::string("Shader library is missing a required runtime request."));
		}
		OutLibrary.State = std::move(Candidate);

		return {};
	}

	auto FShaderCookedLibrary::GetTarget() const -> FShaderTargetIdentity
	{
		return State ? State->Target : FShaderTargetIdentity{};
	}

	auto FShaderCookedLibrary::LoadShaderMap(const FShaderRuntimeRequest& Request,
		std::span<const FShaderType* const> Types, FShaderMapBase& Map) const -> FShaderOperationResult
	{
		if (!State) return std::unexpected(std::string("Shader library is not open."));
		FXxHash128 Identity;
		if (auto Result = BuildShaderRuntimeRequestIdentity(Request, Identity); !Result)
			return Result;
		const auto Found = State->Requests.find(Identity);
		if (Found == State->Requests.end()) return std::unexpected("Shader library request is unavailable");
		std::string Error;
		const auto Payload = State->LoadPayload(Found->second.Range, Found->second.Digest, &Error);
		if (Payload.IsEmpty())
			return std::unexpected(std::move(Error));
		if (Types.size() != Request.Members.size()) return std::unexpected("Wrong cooked shader count");
		std::vector<FShaderMapKey> Keys;
		for (const auto* Type : Types)
		{
			if (!Type) return std::unexpected("Missing registered shader type");
			Keys.push_back({Type});
		}
		std::ranges::sort(Keys, {}, [](const auto& Key) { return Key.Type->GetName(); });
		for (size_t Index = 0; Index < Keys.size(); ++Index)
			if (MakeShaderRuntimeRequestMember(*Keys[Index].Type) != Request.Members[Index])
				return std::unexpected("Cooked shader declaration does not match registration");
		FMemoryReader Reader(Payload.GetBytes());
		return Map.LoadArchive(Reader, *this, Keys);
	}

	auto FShaderMapBase::LoadArchive(FMemoryReader& Reader, const FShaderCookedLibrary& Library,
		std::span<const FShaderMapKey> Keys,
		const std::function<const FShaderBindingContext*(const FShaderMapKey&)>& GetContext, uint32 MaxDescriptors) -> FShaderOperationResult
	{
		FXxHash128 Hash;
		if (!Reader.ReadHash128(Hash)) return std::unexpected("Missing shader resource hash");
		auto ResourceSet = Library.LoadResource(Hash, MaxDescriptors);
		if (!ResourceSet) return std::unexpected(std::move(ResourceSet.error()));
		FBuilder Builder(*this, Library.GetTarget());
		Builder.Shared = std::move(*ResourceSet);
		const auto Stages = Builder.Shared->GetStages();
		uint32 Version, Count;
		if (!Reader.ReadInteger<uint32>(Version) || Version != FShaderBindingContent::Version
			|| !Reader.ReadInteger<uint32>(Count) || Count != Keys.size() || Count > ShaderCompiledOutput::MaximumMapShaders
			|| Stages.size() > Count) return std::unexpected("Incompatible shader map inventory");
		std::vector<bool> Used(Stages.size());
		for (const auto& Key : Keys)
		{
			std::string Name, Factory;
			uint32 Permutation, Slot;
			if (!Key.Type || !Reader.ReadString(Name, 512) || Name != Key.Type->GetName()
				|| !Reader.ReadInteger<uint32>(Permutation) || Permutation != Key.PermutationId
				|| !Reader.ReadString(Factory, 512) || Factory != (Key.Factory ? Key.Factory->GetName() : std::string_view{})
				|| !Reader.ReadInteger<uint32>(Slot) || Slot >= Stages.size()) return std::unexpected("Invalid cooked shader key");
			FShaderBindingContent Bindings;
			if (!Reader.ReadHash128(Bindings.SchemaIdentity)) return std::unexpected("Missing shader binding schema");
			Bindings.MemberIndices.resize(Stages[Slot]->Descriptors.size());
			for (auto& Rank : Bindings.MemberIndices)
				if (!Reader.ReadInteger<uint32>(Rank)) return std::unexpected("Truncated shader member mapping");
			if (auto Added = Builder.AddShader({Key, Slot, std::move(Bindings), GetContext ? GetContext(Key) : nullptr}); !Added)
				return Added;
			Used[Slot] = true;
		}
		if (!Reader.IsAtEnd() || std::ranges::contains(Used, false))
			return std::unexpected("Trailing shader data or unreferenced resource");
		return Builder.FinalizeContent();
	}

	auto FShaderCookedLibrary::LoadShaderCode(FXxHash128 Hash, std::string* OutError) const -> FSharedByteBuffer
	{
		if (OutError) OutError->clear();
		if (State)
		{
			const auto It = State->Codes.find(Hash);
			if (It != State->Codes.end()) return State->LoadPayload(It->second, Hash, OutError);
		}
		if (OutError) *OutError = std::format("Missing cooked shader stage {}.", Hash.ToString());
		return {};
	}

	auto FShaderCookedLibrary::LoadResource(FXxHash128 Hash, uint32 MaxDescriptors) const
		-> std::expected<std::shared_ptr<FShaderMapResource>, std::string>
	{
		if (!State) return std::unexpected("Shader library is not open");
		// Weak ownership avoids a cycle through the resource's pinned library handle.
		std::lock_guard Lock(State->ResourceMutex);
		auto Cached = State->Loaded.find(Hash);
		if (auto Existing = Cached == State->Loaded.end() ? std::shared_ptr<FShaderMapResource>{} : Cached->second.lock())
		{
			if (MaxDescriptors != INDEX_NONE_U32 && std::ranges::any_of(Existing->GetStages(),
				[&](const auto& Stage) { return Stage->Descriptors.size() > MaxDescriptors; }))
				return std::unexpected("Too many shader descriptors");
			return Existing;
		}
		std::vector<FShaderCode> Stages;
		if (auto Payload = State->ReadResource(Hash, MaxDescriptors, Stages); !Payload)
			return std::unexpected(std::move(Payload.error()));
		auto Resource = std::shared_ptr<FShaderMapResource>(new FShaderMapResource(std::move(Stages), *this));
		State->Loaded[Hash] = Resource;
		return Resource;
	}
}
