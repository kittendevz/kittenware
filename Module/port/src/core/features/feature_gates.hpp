#pragma once

namespace FeatureSwitches
{

bool OthEnabled();
bool RaknetEnabled();

bool Logs();
bool InternalUI();
bool AutoExecEnabled();

void SetOthEnabled(bool enabled);
void SetRaknetEnabled(bool enabled);
void SetLogsEnabled(bool enabled);
void SetAutoExecEnabled(bool enabled);
} 
