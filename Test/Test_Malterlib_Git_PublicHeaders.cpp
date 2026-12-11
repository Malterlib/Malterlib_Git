// Copyright © Unbroken AB
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

// This target uses DMibPNoShortCuts to catch public headers that rely on namespace shortcuts.

#include <Mib/Git/Backup>
#include <Mib/Git/Helpers/ConfigParser>
#include <Mib/Git/Helpers/Credentials>
#include <Mib/Git/Helpers/Launch>
#include <Mib/Git/HostingProvider>
#include <Mib/Git/HostingProviderConfig>
#include <Mib/Git/Ignore>
#include <Mib/Git/LfsReleaseStore>
#include <Mib/Git/Policy>
