#include "ShaderCore.h"
#if DURIN_WITH_EDITOR
#include "Shader/IShaderBuildModule.h"
#endif

#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Shader/Shader.h"
#include "ShaderRuntimeRequestInternal.h"
#include "Shader/ShaderData.h"

namespace Durin
{
	namespace
	{
		struct FShaderDataSelection
		{
			EShaderDataDomain Domain;
			const FShaderTargetIdentity& Target;
		};

		struct FShaderDataState
		{
			std::mutex Mutex;
			std::optional<FShaderDataConfiguration> Configuration;
			std::atomic<const FShaderDataSelection*> Selection{nullptr};
			std::vector<FShaderRuntimeRequest> Requests;
			FShaderCookedLibrary Library;
		};

		auto ShaderDataState() -> FShaderDataState&
		{
			static FShaderDataState State;
			return State;
		}
	}

#if DURIN_WITH_EDITOR
	auto FShaderDataConfiguration::Authored(
		EShaderTargetPlatform InTargetPlatform) -> FShaderDataConfiguration
	{
		return {.Domain = EShaderDataDomain::Authored, .TargetPlatform = InTargetPlatform, .TargetProfile = EShaderTargetProfile::EditorValidation};
	}
#endif

	auto FShaderDataConfiguration::Cooked(
		std::filesystem::path InCookRoot,
		EShaderTargetPlatform InTargetPlatform,
		EShaderTargetProfile InTargetProfile) -> FShaderDataConfiguration
	{
		return {EShaderDataDomain::Cooked, InTargetPlatform, InTargetProfile,
			std::move(InCookRoot)};
	}

	auto InitializeShaderData(FShaderDataConfiguration Configuration) -> FShaderOperationResult
	{
#if DURIN_WITH_EDITOR
		if (Configuration.Domain == EShaderDataDomain::Authored)
		{
			if (Configuration.TargetPlatform != EShaderTargetPlatform::Win64
				&& Configuration.TargetPlatform != EShaderTargetPlatform::MacOS)
				return std::unexpected(std::string("Cooked Shader data configuration is invalid."));
			if (!IShaderBuildModule::Get())
			{
				return std::unexpected(std::string("Authored Shader data requires a ShaderBuild module."));
			}
			Configuration.TargetProfile = EShaderTargetProfile::EditorValidation;
			Configuration.CookRoot.clear();
		}
		else if (IShaderBuildModule::Get())
		{
			return std::unexpected(std::string("Cooked Shader data forbids a ShaderBuild module."));
		}
		else
#endif
		if (Configuration.Domain != EShaderDataDomain::Cooked || (Configuration.TargetPlatform != EShaderTargetPlatform::Win64
				&& Configuration.TargetPlatform != EShaderTargetPlatform::MacOS)
			|| Configuration.TargetProfile != EShaderTargetProfile::Game
			|| Configuration.CookRoot.empty()
			|| !Configuration.CookRoot.is_absolute()
			|| Configuration.CookRoot.lexically_normal() != Configuration.CookRoot)
		{
			return std::unexpected(std::string("Cooked Shader data configuration is invalid."));
		}
		FShaderDataState& State = ShaderDataState();
		std::lock_guard Lock(State.Mutex);
		if (State.Configuration)
		{
			return std::unexpected(std::string("Shader data domain is already initialized."));
		}
		State.Configuration = std::move(Configuration);
#if DURIN_WITH_EDITOR
		static const FShaderDataSelection AuthoredWin{EShaderDataDomain::Authored, VulkanShaderTarget};
		static const FShaderDataSelection AuthoredMac{EShaderDataDomain::Authored, MetalShaderTarget};
#endif
		static const FShaderDataSelection CookedWin{EShaderDataDomain::Cooked, VulkanShaderTarget};
		static const FShaderDataSelection CookedMac{EShaderDataDomain::Cooked, MetalLibraryShaderTarget};
		const bool Mac = State.Configuration->TargetPlatform == EShaderTargetPlatform::MacOS;
		const auto* Selection = Mac ? &CookedMac : &CookedWin;
#if DURIN_WITH_EDITOR
		if (State.Configuration->Domain == EShaderDataDomain::Authored) Selection = Mac ? &AuthoredMac : &AuthoredWin;
#endif
		State.Selection.store(Selection, std::memory_order_release);

		return {};
	}

	auto ShutdownShaderData() -> void
	{
		FShaderDataState& State = ShaderDataState();
		std::lock_guard Lock(State.Mutex);
		State.Library = {};
		State.Requests.clear();
		State.Configuration.reset();
		State.Selection.store(nullptr, std::memory_order_release);
	}

	static auto GetShaderDataSelection() -> const FShaderDataSelection&
	{
		const auto* Selection = ShaderDataState().Selection.load(std::memory_order_acquire);
		requiref(Selection, "Shader data has not been initialized");
		return *Selection;
	}

	auto GetRuntimeShaderTarget() -> FShaderTargetIdentity
	{
		const auto& Selection = GetShaderDataSelection();
#if DURIN_WITH_EDITOR
		// An explicit backend can differ from the platform's authored shader default.
		if (Selection.Domain == EShaderDataDomain::Authored)
			if (const auto Backend = GetActiveRHIBackend())
				return *Backend == ERHIBackend::Metal ? MetalShaderTarget : VulkanShaderTarget;
#endif
		return Selection.Target;
	}

	auto GetShaderDataDomain() -> EShaderDataDomain
	{
		return GetShaderDataSelection().Domain;
	}

	static auto OpenCookedLibrary(FShaderDataState& State) -> FShaderOperationResult
	{
		if (!State.Configuration || State.Configuration->Domain != EShaderDataDomain::Cooked)
			return std::unexpected("Cooked Shader data was requested outside the Cooked domain.");
		if (!State.Library.IsOpen())
		{
			if (auto Result = FreezeShaderRuntimeInventory(State.Configuration->TargetPlatform, State.Configuration->TargetProfile, State.Requests); !Result) return Result;
			const std::filesystem::path LibraryPath = State.Configuration->CookRoot
				/ ShaderCookedLibraryRelativePath;
			if (auto Result = FShaderCookedLibrary::Open(LibraryPath, State.Configuration->TargetPlatform, State.Configuration->TargetProfile, State.Requests, State.Library); !Result) return Result;
		}
		return {};
	}

	auto GetCookedShaderLibrary() -> std::expected<FShaderCookedLibrary, std::string>
	{
		auto& State = ShaderDataState();
		std::lock_guard Lock(State.Mutex);
		if (auto Result = OpenCookedLibrary(State); !Result) return std::unexpected(Result.error());
		return State.Library;
	}

	auto LoadCookedShaderRuntimeRequest(
		std::string_view RequestName,
		std::span<const FShaderType* const> ShaderTypes,
		FShaderMapBase& Map) -> FShaderOperationResult
		{
			Map.Reset();
		FShaderDataState& State = ShaderDataState();
		std::unique_lock Lock(State.Mutex);
		if (auto Result = OpenCookedLibrary(State); !Result) return Result;
		const auto Found = std::ranges::find_if(State.Requests,
			[RequestName](const FShaderRuntimeRequest& Request) {
				return Request.Name == RequestName;
			});
		if (Found == State.Requests.end())
		{
			return std::unexpected(std::format("Cooked Shader request '{}' is not registered.", (std::string(RequestName))));
		}
		if (Found->Members.size() != ShaderTypes.size())
		{
			return std::unexpected(std::string("Cooked Shader request type count does not match registration."));
		}
		for (size_t Index = 0; Index < ShaderTypes.size(); ++Index)
		{
			if (!ShaderTypes[Index]) return std::unexpected("Missing cooked shader type.");
			const auto Member = Private::MakeShaderRuntimeRequestMember(*ShaderTypes[Index]);
			if (!Member) return std::unexpected(Member.error());
			if (*Member != Found->Members[Index])
				return std::unexpected("Cooked shader declaration does not match registration.");
		}
		auto Library = State.Library;
		auto Request = *Found;
		Lock.unlock();
		FCookedShaderMapContent Content;
		if (auto Result = Library.LoadContent(Request, Content); !Result) return Result;
		std::vector<FShaderMapEntry> Entries;
		for (auto* Type : ShaderTypes) Entries.push_back({{Type}, static_cast<uint32>(Entries.size())});
		return Map.InitializeSharedContent(Entries, std::move(Content.Stages), Library, Content.Bindings);
	}

}
