#include "base/fc_answers.hpp"

#include <mutex>

namespace base {
namespace {
std::mutex g_mu;
std::vector<FcAnswer> g_q;
}  // namespace

void fc_answer_put(const FcAnswer& a) {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_q.size() >= 512) g_q.erase(g_q.begin());
    g_q.push_back(a);
}

void fc_answers_take(std::vector<FcAnswer>* out) {
    std::lock_guard<std::mutex> l(g_mu);
    out->swap(g_q);
    g_q.clear();
}

}  // namespace base
