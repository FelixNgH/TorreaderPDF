// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once

class QString;

bool replaceFileAtomically(const QString& source, const QString& destination,
                           QString* error = nullptr);
