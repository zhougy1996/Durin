#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"
#include "Serialization/SharedByteBuffer.h"

#include "RenderCoreAPI.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	class FShaderType;
	inline constexpr uint32 ShaderCookedLibrarySchemaVersion = 10;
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
	RENDERCORE_API auto ResetShaderRuntimeInventoryForTesting() -> void;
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

	// Supplies one complete value and opaque production provenance to encoding.
	struct FShaderCookedLibraryRecord
	{
		FShaderRuntimeRequest Request;
		FXxHash128 ProductionIdentity;
		FShaderCompilerOutput Output;
	};

	using FMaterialShaderCodeTable = std::map<FXxHash128, FSharedByteBuffer>;

	RENDERCORE_API auto EncodeShaderCookedLibrary(
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		std::span<const FShaderCookedLibraryRecord> Records,
		FByteBuffer& OutBytes, const FMaterialShaderCodeTable& MaterialCode = {}) -> FShaderOperationResult;

	// Opens the directory and verifies each payload when first requested.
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
		RENDERCORE_API static auto OpenBytes(
			std::shared_ptr<const FByteBuffer> Bytes,
			EShaderTargetPlatform TargetPlatform,
			EShaderTargetProfile TargetProfile,
			std::span<const FShaderRuntimeRequest> RequiredRequests,
			FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult;
		RENDERCORE_API auto FindMaterialCode(FXxHash128 Hash, std::string* OutError = nullptr) const -> FSharedByteBuffer;
		RENDERCORE_API auto GetMaterialCodeCount() const -> size_t;
		RENDERCORE_API auto Load(const FShaderRuntimeRequest& Request, FShaderCompilerOutput& OutOutput) const -> FShaderOperationResult;
		[[nodiscard]] auto IsOpen() const -> bool { return State != nullptr; }
		RENDERCORE_API auto GetRecordCount() const -> uint32;
		RENDERCORE_API auto GetGenerationIdentity() const -> FXxHash128;

	private:
		struct FState;
		static auto OpenDirectory(std::shared_ptr<FState> Candidate,
			EShaderTargetPlatform TargetPlatform, EShaderTargetProfile TargetProfile,
			std::span<const FShaderRuntimeRequest> RequiredRequests,
			FShaderCookedLibrary& OutLibrary) -> FShaderOperationResult;
		std::shared_ptr<const FState> State;
	};
}
