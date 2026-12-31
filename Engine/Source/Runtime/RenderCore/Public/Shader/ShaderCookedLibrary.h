#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"
#include "Serialization/SharedByteBuffer.h"

#include "RenderCoreAPI.h"
#include "Shader/ShaderMapContent.h"

namespace Durin
{
	class FShaderType;
	class FShaderMapBase;
	class FShaderMapResource;
	inline constexpr uint32 ShaderCookedLibrarySchemaVersion = 27;
	inline constexpr std::string_view ShaderCookedLibraryRelativePath =
		"Shaders/ShaderLibrary.dslb";

	// Separates exact Global Shader sets from finite feature-owned programs.
	enum class EShaderRuntimeRequestCategory : uint32
	{
		GlobalSet = 1,
		FeatureProgram = 2,
	};

	// Declares which target profiles may select a registered request.
	enum class EShaderRequestEligibility : uint8
	{
		GameAndEditor,
		EditorOnly,
	};

	// Carries one ordered, source-independent member of a runtime request.
	struct FShaderRuntimeRequestMember
	{
		std::string TypeName;
		std::string EntryPoint;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		FXxHash128 ParameterSchemaIdentity{};

		auto operator==(const FShaderRuntimeRequestMember&) const -> bool = default;
	};

	// Describes one exact non-Material Shader output without authoring identity.
	struct FShaderRuntimeRequest
	{
		EShaderTargetPlatform TargetPlatform = EShaderTargetPlatform::Invalid;
		EShaderTargetProfile TargetProfile = EShaderTargetProfile::Invalid;
		EShaderRuntimeRequestCategory Category =
			EShaderRuntimeRequestCategory::GlobalSet;
		std::string Owner;
		std::string Name;
		std::vector<FShaderRuntimeRequestMember> Members;

		auto operator==(const FShaderRuntimeRequest&) const -> bool = default;
	};

	class FShaderRequestRegistration;
	RENDERCORE_API auto RegisterShaderRuntimeRequest(
		FShaderRuntimeRequest Request,
		EShaderRequestEligibility Eligibility,
		FShaderRequestRegistration& OutRegistration,
		std::span<const FShaderType* const> BuildTypes = {}) -> FShaderOperationResult;

	// Owns registration of one target-filtered request contribution.
	class FShaderRequestRegistration final
	{
	public:
		FShaderRequestRegistration() = default;
		RENDERCORE_API ~FShaderRequestRegistration();
		FShaderRequestRegistration(const FShaderRequestRegistration&) = delete;
		auto operator=(const FShaderRequestRegistration&)
			-> FShaderRequestRegistration& = delete;
		RENDERCORE_API FShaderRequestRegistration(
			FShaderRequestRegistration&& Other) noexcept;
		RENDERCORE_API auto operator=(FShaderRequestRegistration&& Other) noexcept
			-> FShaderRequestRegistration&;
		[[nodiscard]] auto IsValid() const -> bool { return Handle != 0; }
		RENDERCORE_API auto Reset() -> FShaderOperationResult;

	private:
		explicit FShaderRequestRegistration(uint64 InHandle) : Handle(InHandle) {}
		uint64 Handle = 0;
		friend RENDERCORE_API auto RegisterShaderRuntimeRequest(
			FShaderRuntimeRequest, EShaderRequestEligibility,
			FShaderRequestRegistration&, std::span<const FShaderType* const>)
			-> FShaderOperationResult;
	};

	RENDERCORE_API auto GetRegisteredShaderRuntimeRequests(EShaderTargetProfile Profile, EShaderRuntimeRequestCategory Category)
		-> std::vector<FShaderRuntimeRequest>;

	RENDERCORE_API auto FreezeShaderRuntimeInventory(
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		std::vector<FShaderRuntimeRequest>& OutRequests) -> FShaderOperationResult;
	RENDERCORE_API auto BuildShaderRuntimeRequestIdentity(
		const FShaderRuntimeRequest& Request,
		FXxHash128& OutIdentity) -> FShaderOperationResult;
	RENDERCORE_API auto GetShaderRuntimeRequestBuildTypes(
		const FShaderRuntimeRequest& Request,
		std::vector<const FShaderType*>& OutTypes) -> FShaderOperationResult;

	// Registers one finite feature-owned Shader program and its build types.
	class FShaderProgramRegistration final
	{
	public:
		RENDERCORE_API FShaderProgramRegistration(
			std::string_view Owner,
			std::string_view Name,
			EShaderRequestEligibility Eligibility,
			std::initializer_list<const FShaderType*> Types);
		[[nodiscard]] auto IsValid() const -> bool
		{
			return Registration.IsValid();
		}

	private:
		FShaderRequestRegistration Registration;
	};

#if DURIN_WITH_EDITOR
	class FShaderCookedLibrary;

	// Detached from any Cook session. A transferred map needs only its source hash.
	class FShaderMapResourceCode
	{
	public:
		RENDERCORE_API auto ReadReference(FByteView Archive) -> FShaderOperationResult;
	private:
		friend class FShaderMapBase;
		friend class FShaderLibraryCooker;
		FXxHash128 Hash{};
		FSharedByteBuffer Metadata;
		std::shared_ptr<const FShaderMapResource> Resource;
	};

	// Owner-thread scope. Nested tool invocations restore the enclosing session.
	class FShaderLibraryCooker final
	{
	public:
		RENDERCORE_API FShaderLibraryCooker(EShaderTargetPlatform Platform, EShaderTargetProfile Profile);
		RENDERCORE_API ~FShaderLibraryCooker();
		FShaderLibraryCooker(const FShaderLibraryCooker&) = delete;
		auto operator=(const FShaderLibraryCooker&) -> FShaderLibraryCooker& = delete;

		RENDERCORE_API static auto AddShaderCode(std::string_view Package, std::span<const FShaderMapResourceCode> Maps)
			-> FShaderOperationResult;
		RENDERCORE_API static auto AddShaderMap(const FShaderRuntimeRequest& Request, FXxHash128 Production,
			const FShaderMapBase& Map) -> FShaderOperationResult;
		RENDERCORE_API auto OpenPrevious(const std::filesystem::path& ContentRoot, FXxHash128 Digest,
			const std::function<bool()>& IsCancelled = {}) -> bool;
		RENDERCORE_API auto FinishPopulate(std::span<const std::string_view> ReusedPackages,
			const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion;
		RENDERCORE_API auto Save(FByteBuffer& OutBytes, uint64 MaxBytes = std::numeric_limits<uint64>::max()) const -> FShaderOperationResult;
	private:
		struct FArchiveData;
		std::unique_ptr<FArchiveData> Data;
		EShaderTargetPlatform Platform;
		EShaderTargetProfile Profile;
		FShaderLibraryCooker* Previous;
		auto Register(const FShaderMapResourceCode& Code) -> FShaderOperationResult;
		auto Import(const FShaderCookedLibrary& Library, FXxHash128 Hash) -> FShaderOperationResult;
	};
#endif

	// Pins the open file and immutable directory. Callers own the bytes returned by reads.
	class FShaderCookedLibrary final
	{
	public:
		FShaderCookedLibrary() = default;
		RENDERCORE_API static auto Open(
			const std::filesystem::path& Path,
			EShaderTargetPlatform TargetPlatform,
			EShaderTargetProfile TargetProfile,
			std::span<const FShaderRuntimeRequest> RequiredRequests,
			FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult;
		RENDERCORE_API auto GetTarget() const -> FShaderTargetIdentity;
		RENDERCORE_API auto LoadResource(FXxHash128 Hash, uint32 MaxDescriptors = INDEX_NONE_U32) const
			-> std::expected<std::shared_ptr<FShaderMapResource>, std::string>;
		RENDERCORE_API auto LoadShaderCode(FXxHash128 Hash, std::string* OutError = nullptr) const -> FSharedByteBuffer;
		RENDERCORE_API auto LoadShaderMap(const FShaderRuntimeRequest& Request,
			std::span<const FShaderType* const> Types, FShaderMapBase& Map) const -> FShaderOperationResult;
		[[nodiscard]] auto IsOpen() const -> bool { return State != nullptr; }

	private:
		friend class FShaderLibraryCooker;
		struct FState;
		static auto OpenDirectory(std::shared_ptr<FState> Candidate,
			EShaderTargetPlatform TargetPlatform, EShaderTargetProfile TargetProfile,
			std::span<const FShaderRuntimeRequest> RequiredRequests,
			FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult;
		std::shared_ptr<const FState> State;
	};
}
