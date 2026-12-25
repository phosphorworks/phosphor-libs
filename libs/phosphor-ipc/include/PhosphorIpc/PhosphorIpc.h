// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Umbrella header for PhosphorIpc. Consumers wanting the whole public
// surface can `#include <PhosphorIpc/PhosphorIpc.h>`; targeted
// consumers should include the specific header they need.

#include <PhosphorIpc/IpcAccess.h>
#include <PhosphorIpc/IpcCallContext.h>
#include <PhosphorIpc/IpcClient.h>
#include <PhosphorIpc/IpcDescriptorChannel.h>
#include <PhosphorIpc/IpcEngine.h>
#include <PhosphorIpc/IpcPendingReply.h>
#include <PhosphorIpc/IpcProtocol.h>
#include <PhosphorIpc/IpcReconnectingClient.h>
#include <PhosphorIpc/IpcRouter.h>
#include <PhosphorIpc/IpcSchemaFile.h>
#include <PhosphorIpc/IpcSchemaGenerator.h>
#include <PhosphorIpc/IpcTarget.h>
#include <PhosphorIpc/SingleInstanceSocket.h>
#include <PhosphorIpc/UniqueFd.h>
