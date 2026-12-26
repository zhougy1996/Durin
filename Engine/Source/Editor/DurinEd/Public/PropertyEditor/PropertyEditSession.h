#pragma once

#include "CoreMinimal.h"

#include "DObject/StrongObjectPtr.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Transactions/Transactor.h"
#include "Templates/GuardValue.h"

namespace Durin::PropertyEditor
{
	// One property edit, independent of widget identity and frame scheduling.
	class FPropertyEditSession
	{
	public:
		DURINED_API ~FPropertyEditSession();
		FPropertyEditSession() = default;
		FPropertyEditSession(const FPropertyEditSession&) = delete;
		auto operator=(const FPropertyEditSession&) -> FPropertyEditSession& = delete;
		// Join an enclosing batch automatically. The flag only controls opening a new recording.
		DURINED_API auto Begin(std::shared_ptr<IPropertyHandle> Handle, bool bShouldTransact = true,
			bool bPreview = false, std::string* OutError = nullptr) -> bool;

		// Success includes an unchanged proposal. The handle owns validation and publication.
		template<typename T>
		auto Update(const T& Value, std::string* OutError = nullptr) -> bool
		{
			return Apply([&](IPropertyHandle& Handle) {
				if constexpr (std::is_same_v<T, FPropertyValueSnapshot>)
					return Handle.SetValueFromSnapshot(Value, InteractiveFlags).has_value();
				else
					return Handle.SetValue(Value, InteractiveFlags) == FPropertyAccess::Success;
			}, OutError);
		}

		enum class EFinishResult { Closed, Deferred, NoLongerEditable, Failed };
		DURINED_API auto Finish(bool bRestorePreview, std::string* OutError = nullptr, bool* OutChanged = nullptr) -> EFinishResult;
		auto Commit(std::string* Error = nullptr) -> bool { return Accepted(Finish(false, Error)); }
		auto Cancel(std::string* Error = nullptr, bool* Changed = nullptr) -> bool { return Accepted(Finish(true, Error, Changed)); }
		auto IsActive() const -> bool { return ActiveHandle != nullptr; }
		auto HasPreview() const -> bool { return PreviewBaseline.has_value(); }
		// Used by handle publication before and after synchronous callbacks.
		DURINED_API static auto CanPublish() -> bool;
		auto IsEditingObject(const DObject* Object) const -> bool { return ActiveHandle && std::ranges::any_of(Owners, [Object](const auto& Owner) { return Owner.Get() == Object; }); }
		auto MatchesTarget(const FPropertyEditTarget& Target) const -> bool
		{ return ActiveHandle && ActiveHandle->ResolveTarget().MatchesContinuousEdit(Target); }
		auto ResolveTarget() const -> FPropertyEditTarget { return ActiveHandle ? ActiveHandle->ResolveTarget() : FPropertyEditTarget{}; }

	private:
		friend class ::Durin::FPropertyView;
		friend class ::Durin::FPropertyEditController;
		static constexpr auto InteractiveFlags = EPropertyValueSetFlags::InteractiveChange | EPropertyValueSetFlags::NotTransactable;
		static auto Accepted(EFinishResult Result) -> bool
		{ return Result == EFinishResult::Closed || Result == EFinishResult::Deferred; }
		static auto CanBegin() -> bool;
		static auto CanEditNow(const IPropertyHandle& Handle) -> bool;
		DURINED_API static auto CurrentWriter() -> FPropertyEditSession*&;
		auto IsCurrent() const -> bool;
		auto CloseRecording(bool bDiscard) -> bool;
		DURINED_API auto BeginInput(std::string* OutError) -> bool;
		DURINED_API auto EndInput(std::string* OutError) -> bool;
		auto UpdateDraft(FPropertyValueDraft& Draft, bool* OutChanged, std::string* OutError) -> bool;
		template<typename TWrite>
		auto Apply(TWrite&& Write, std::string* OutError) -> bool
		{
			bool bWritten = false;
			{
				const TGuardValue Guard(InputDepth, InputDepth + 1);
				if (BeginInput(OutError))
				{
					const TGuardValue Scope(CurrentWriter(), this);
					bWritten = Write(*ActiveHandle);
					if (!bWritten && OutError) *OutError = ActiveHandle->GetLastError();
				}
			}
			return EndInput(OutError) && bWritten;
		}
		static auto RestorePreview(IPropertyHandle& Handle, const FPropertyValueSnapshot& Original)
			-> std::expected<bool, std::string>;
		int32 InputDepth = 0;
		std::optional<bool> PendingFinish;
		std::shared_ptr<IPropertyHandle> ActiveHandle;
		std::vector<TStrongObjectPtr<DObject>> Owners;
		// No binding means unrecorded. An idle binding waits for the first update.
		std::optional<FTransactionToken> Binding;
		std::optional<FScopedTransaction> Owned;
		std::optional<ETransactionStateEventType> Callback;
		bool bFinishing = false;
		// Engaged for previews, populated immediately before the first write.
		std::optional<std::vector<FPropertyValueSnapshot>> PreviewBaseline;
	};
}
