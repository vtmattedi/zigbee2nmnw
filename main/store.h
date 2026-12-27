#pragma once
// Paired devices in flash, one entry each.
#include "devices.h"

namespace store
{
std::vector<devices::Device> load();
bool save(const devices::Device &device);
void erase(const devices::Device &device);
}
