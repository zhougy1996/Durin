#pragma once

#if DURIN_WITH_EDITOR
#include "CoreMinimal.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	enum class EShaderBuildPriority : uint8 { High, Normal, Low };
	enum class EShaderBuildWaitResult : uint8 { Completed, WouldBlock, InvalidRequest };
	struct FShaderBuildRequestOptions
	{
		EShaderBuildPriority Priority = EShaderBuildPriority::Normal;
		std::function<bool()> IsCancelled;
		// Explicit caller-boundary execution, usable without the Core scheduler.
		bool bInlineExecution = false;
		// Optional previously captured native producer provenance. This permits
		// exact native-action cache replay without probing an installed SDK.
		std::string NativeProducerIdentity;
		// Requires explicit provenance; a native miss/corrupt hit fails without tools.
		bool bNativeCacheOnly = false;
	};
	using FShaderBuildCompletion = std::function<void(FShaderCompilerResult)>;
	class IShaderBuildRequest
	{
	public:
		virtual ~IShaderBuildRequest() = default;
		virtual auto RequestCancel() -> bool = 0;
		virtual auto SetPriority(EShaderBuildPriority Priority) -> void = 0;
		virtual auto Wait() -> EShaderBuildWaitResult = 0;
		virtual auto IsComplete() const -> bool = 0;
	};
	// Engine jobs are submitted only through FShaderCompilingManager.
	// Moving transfers cancellation authority; backend handles already represent started work.
	// Cancellation also completes an unsubmitted request; Wait joins request end.
	class FShaderBuildHandle
	{
	public:
		FShaderBuildHandle() = default;
		explicit FShaderBuildHandle(std::shared_ptr<IShaderBuildRequest> InRequest) : Request(std::move(InRequest)) {}
		~FShaderBuildHandle() { RequestCancel(); }
		FShaderBuildHandle(FShaderBuildHandle&&) noexcept = default;
		auto operator=(FShaderBuildHandle&& Other) noexcept -> FShaderBuildHandle&
		{ if (this != &Other) { RequestCancel(); Request = std::move(Other.Request); } return *this; }
		FShaderBuildHandle(const FShaderBuildHandle&) = delete;
		auto operator=(const FShaderBuildHandle&) -> FShaderBuildHandle& = delete;
		auto RequestCancel() const -> bool { return Request && Request->RequestCancel(); }
		auto SetPriority(EShaderBuildPriority Priority) const -> void { if (Request) Request->SetPriority(Priority); }
		auto Wait() const -> EShaderBuildWaitResult { return Request ? Request->Wait() : EShaderBuildWaitResult::InvalidRequest; }
		auto IsComplete() const -> bool { return !Request || Request->IsComplete(); }
	private:
		friend class FShaderCompilingManager;
		std::shared_ptr<IShaderBuildRequest> Request;
	};
}
#endif
