#pragma once
#include "CoreMinimal.h"
#include "Panels/ContentBrowserModel.h"
namespace Durin::ContentBrowser::Private
{

	struct FContentBrowserModelFixtureAccess
	{
		static auto Wait(FContentBrowserModel& Model) -> void
		{
			Wait(Model, [&] { Model.PumpPendingSnapshots(); });
		}

		static auto Wait(FContentBrowserModel& Model, auto Pump) -> void
		{
			const std::weak_ptr<void> Lifetime = Model.EventLifetime;
			do
			{
				Pump();
				if (Lifetime.expired()) return;
				if (Model.ItemsTask.IsValid()) (void)Model.ItemsTask.Wait();
				if (Model.TreeTask.IsValid()) (void)Model.TreeTask.Wait();
			} while (Model.ItemsTask.IsValid() || Model.TreeTask.IsValid() || Model.IsLoading()
				|| !Model.RequestedDirectoryChildrenSnapshots.empty());
		}
	};
}
