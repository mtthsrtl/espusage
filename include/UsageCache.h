#pragma once
#include "providers/UsageProvider.h"

// Persist last-good Cursor/Codex/Claude snapshots in NVS so the display and
// /api/usage can show values immediately after reboot instead of NO DATA.

bool usageCacheLoad(UsageSnapshot &cursor, UsageSnapshot &codex, UsageSnapshot &claude);
bool usageCacheSaveProvider(char which, const UsageSnapshot &snapshot);
bool usageCacheSaveAll(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude);
