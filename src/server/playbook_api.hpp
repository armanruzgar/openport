#pragma once
#include "openport/server/api.hpp"
namespace openport::server {
struct DeferredRead;
/// The playbook and pass-odds reads; nullopt for any other route. With `deferred`, a
/// pass-odds simulation fills it and returns nullopt instead of running here.
std::optional<ApiResponse> playbook_read(const ApiRequest& request, const MetricsSource& source, DeferredRead* deferred = nullptr);
bool playbook_write(const ApiRequest& request, MetricsSource& source, ApiCompletion complete);
}
