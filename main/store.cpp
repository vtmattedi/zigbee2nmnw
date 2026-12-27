#include "store.h"
#include <cstdio>
#include <esp_log.h>
#include <nvs.h>

namespace store
{
namespace
{
constexpr const char *TAG = "store";
constexpr const char *Namespace = "z2n_devices";

// NVS keys have 15 characters: the last seven bytes of the address, which hold
// the whole serial number.
std::string key(const devices::Device &device)
{
    char text[15];
    for (int i = 0; i < 7; ++i)
        std::snprintf(text + 2 * i, 3, "%02x", device.ieee[i]);
    return text;
}
}

std::vector<devices::Device> load()
{
    std::vector<devices::Device> result;
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READONLY, &handle) != ESP_OK)
        return result; // nothing was ever saved
    nvs_iterator_t it = nullptr;
    for (esp_err_t err = nvs_entry_find_in_handle(handle, NVS_TYPE_BLOB, &it); err == ESP_OK; err = nvs_entry_next(&it))
    {
        nvs_entry_info_t entry;
        nvs_entry_info(it, &entry);
        size_t length = 0;
        devices::Device device;
        std::string text;
        if (nvs_get_blob(handle, entry.key, nullptr, &length) == ESP_OK)
        {
            text.resize(length);
            if (nvs_get_blob(handle, entry.key, text.data(), &length) == ESP_OK && devices::decode(text, device))
            {
                result.push_back(device);
                continue;
            }
        }
        ESP_LOGE(TAG, "entry %s cannot be read", entry.key);
    }
    nvs_release_iterator(it);
    nvs_close(handle);
    return result;
}

bool save(const devices::Device &device)
{
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK)
        return false;
    const std::string text = devices::encode(device);
    const bool saved = nvs_set_blob(handle, key(device).c_str(), text.data(), text.size()) == ESP_OK &&
                       nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    if (!saved)
        ESP_LOGE(TAG, "%s was not saved", zclmap::address(device.ieee).c_str());
    return saved;
}

void erase(const devices::Device &device)
{
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK)
        return;
    nvs_erase_key(handle, key(device).c_str());
    nvs_commit(handle);
    nvs_close(handle);
}
}
