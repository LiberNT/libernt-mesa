/*
 * PROJECT:     LiberNT Direct3D 10/11 Gallium UMD
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keep a software renderer's work behind the fence waits queued on its context
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

#include "DriverIncludes.h"

struct Device;
struct Order;

bool
OrderCreate(Device *pDevice);

void
OrderDestroy(Device *pDevice);

void
OrderFinish(Device *pDevice);

void
OrderInstall(D3D11_1DDI_DEVICEFUNCS *pDeviceFuncs);
