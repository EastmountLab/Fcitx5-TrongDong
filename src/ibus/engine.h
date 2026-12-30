/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef TD_IBUS_ENGINE_H
#define TD_IBUS_ENGINE_H
#include <ibus.h>
G_BEGIN_DECLS
GType td_ibus_engine_type(void);
IBusEngine* td_ibus_engine_new(const gchar* name, const gchar* path, GDBusConnection* connection);
G_END_DECLS
#endif
