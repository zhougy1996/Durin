#include "EditorSupportDelegates.h"

#if DURIN_WITH_EDITOR
namespace Durin
{
	TMulticastDelegate<void()> FEditorSupportDelegates::PackagesReloaded;
	TMulticastDelegate<void()> FEditorSupportDelegates::RedrawAllViewports;
	TMulticastDelegate<void(DLevel&)> FEditorSupportDelegates::InvalidateHitProxies;
	TMulticastDelegate<void(DLevel&, FActorHierarchyChange)> FEditorSupportDelegates::ActorHierarchyChanged;
	TMulticastDelegate<void(DLevel&, EActorFolderChange, FGuid)> FEditorSupportDelegates::ActorFolderChanged;
}
#endif
