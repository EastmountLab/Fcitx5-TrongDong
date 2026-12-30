/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "runtime.hpp"
extern "C" TdEngine* td_c_engine_new(void) { return td_engine_new(); }
extern "C" void td_c_engine_free(TdEngine* e) { td_engine_free(e); }
extern "C" int td_c_engine_configure(TdEngine* e, const TdConfig* c) {
    return td_engine_configure(e, c);
}
extern "C" TdContext* td_c_context_new(void) { return td_context_new(); }
extern "C" void td_c_context_free(TdContext* c) { td_context_free(c); }
extern "C" void td_c_context_reset(TdContext* c) { td_context_reset(c); }
extern "C" int td_c_step(TdEngine* e, TdContext* c, const TdFrame* f, uint32_t key, TdPlan* p) {
    return td_step_bridge(e, c, f, key, p);
}
extern "C" int td_c_choose_mode(TdEngine* e, TdContext* c, const TdFrame* f, uint8_t mode) {
    return td_choose_mode(e, c, f, mode);
}
extern "C" uint8_t td_c_codec(const TdEngine* e, const TdFrame* f) { return td_codec(e, f); }
