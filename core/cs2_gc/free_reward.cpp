#include "core/cs2_gc/free_reward.hpp"

#include <algorithm>
#include <chrono>

#include "core/cs2_gc/gc_emsg.hpp"
#include "core/cs2_gc/gc_session.hpp"
#include "core/i18n/i18n.hpp"
#include "core/log.hpp"
#include "core/steam_auth/gen/cstrike15_gcmessages.pb.h"

namespace sam::cs2_gc {

bool redeem_free_reward(GcSession& gc, const std::vector<std::uint64_t>& item_ids,
                        std::string& error) {
    const PersonalStore& store = gc.personal_store();
    if (!store.loaded) {
        error = en("The weekly drop has not loaded yet.");
        return false;
    }
    if (item_ids.empty()) {
        error = en("No items are selected.");
        return false;
    }
    if (item_ids.size() > store.redeemable_balance) {
        error = en_n("You can claim only {n} item.", "You can claim only {n} items.", store.redeemable_balance);
        return false;
    }
    for (const std::uint64_t id : item_ids)
        if (std::find(store.items.begin(), store.items.end(), id) == store.items.end()) {
            error = en("This item can no longer be claimed.");
            return false;
        }

    GcNotification stale;
    while (gc.pop_notification(stale)) {
    }

    CMsgGCCstrike15_v2_ClientRedeemFreeReward req;
    req.set_generation_time(store.generation_time);
    req.set_redeemable_balance(store.redeemable_balance);
    for (const std::uint64_t id : item_ids) req.add_items(id);
    if (!gc.send_gc(GcMsg::ClientRedeemFreeReward, req)) {
        error = en("The claim could not be sent.");
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        GcNotification n;
        while (gc.pop_notification(n))
            if (n.request == NotifyRedeemFreeReward) {
                SAM_LOG_INFO("gc: weekly reward claimed ({} item(s))", item_ids.size());
                return true;
            }
        if (!gc.pump(500)) {
            error = en("The connection dropped while the weekly drop was being claimed.");
            return false;
        }
    }
    error = en("Claiming the weekly drop timed out.");
    return false;
}

}  // namespace sam::cs2_gc
