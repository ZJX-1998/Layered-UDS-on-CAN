#include "can_iso_tp.h"
static void TP_CALL confirm(can_iso_tp_link_t*, tp_addressing_type_t, const uint8_t*, uint32_t, tp_result_t) {}
int main() {
    tp_abi_info_t a{};
    tp_n_usdata_confirm_fn cb = confirm;
    return can_iso_tp_get_abi_info(&a, sizeof(a)) != TP_STATUS_OK || a.abi_version != TP_ABI_VERSION || cb == nullptr;
}
