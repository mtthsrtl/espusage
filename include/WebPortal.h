#pragma once
#include "AppConfig.h"
#include "providers/UsageProvider.h"
#include "providers/BambuProvider.h"
#include "providers/ShellyProvider.h"
using UsageRefreshHandler = void (*)();
using ViewChangeHandler = bool (*)(const char *screen);
using BambuSessionHandler = void (*)();
using ShellySessionHandler = void (*)();
using ShellyRefreshHandler = bool (*)();
using OtaGateHandler = void (*)(bool busy);
using HaPushHandler = void (*)(const UsageSnapshot &cursor, const UsageSnapshot &codex, const UsageSnapshot &claude);
void webOnHaPush(HaPushHandler handler);
void webBegin(AppConfig &config, bool setupMode, UsageRefreshHandler refreshHandler, ViewChangeHandler viewHandler = nullptr, BambuSessionHandler sessionHandler = nullptr, ShellySessionHandler shellyHandler = nullptr, ShellyRefreshHandler shellyRefresh = nullptr, OtaGateHandler otaGate = nullptr);
void webLoop();
bool webOtaBusy();
void webUpdateUsage(const UsageSnapshot &codex, const UsageSnapshot &cursor, const UsageSnapshot &claude);
void webUpdatePrint(const BambuStatus &status);
void webUpdateShelly(const ShellyStatus &status);
