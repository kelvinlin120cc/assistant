// SPDX-License-Identifier: Apache-2.0

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "app_wifi_prov_saved.h"

int main(void) {
    const app_wifi_prov_saved_entry_t entries[] = {
        {"Home-5G", "home-secret"},
        {"Guest", ""},
    };
    char out[65];

    assert(app_wifi_prov_find_saved_password(entries, 2, "Home-5G", out,
                                             sizeof(out)) == ESP_OK);
    assert(strcmp(out, "home-secret") == 0);

    assert(app_wifi_prov_find_saved_password(entries, 2, "Guest", out,
                                             sizeof(out)) == ESP_OK);
    assert(out[0] == '\0');

    assert(app_wifi_prov_find_saved_password(entries, 2, "Office", out,
                                             sizeof(out)) == ESP_ERR_NOT_FOUND);
    assert(out[0] == '\0');

    assert(app_wifi_prov_find_saved_password(NULL, 0, "Home-5G", out,
                                             sizeof(out)) == ESP_ERR_NOT_FOUND);
    assert(app_wifi_prov_find_saved_password(entries, 2, "", out,
                                             sizeof(out)) == ESP_ERR_INVALID_ARG);
    assert(app_wifi_prov_find_saved_password(entries, 2, "Home-5G", out,
                                             8) == ESP_ERR_INVALID_SIZE);

    printf("app_wifi_prov saved-password lookup: OK\n");
    return 0;
}
