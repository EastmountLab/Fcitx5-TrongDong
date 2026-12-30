/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "engine.h"
#include <ibus.h>
int main(int argc, char** argv) {
    (void)argc;
    ibus_init();
    IBusBus* bus = ibus_bus_new();
    if (!ibus_bus_is_connected(bus))
        return 1;
    GDBusConnection* connection = ibus_bus_get_connection(bus);
    IBusFactory* factory = ibus_factory_new(connection);
    ibus_factory_add_engine(factory, "trongdong", td_ibus_engine_type());
    IBusComponent* component = ibus_component_new(
        "org.fcitx.TrongDong.IBus", "Trong Dong Vietnamese input method", "0.1.0",
        "GPL-3.0-or-later", "Kazoku <k4zoku@disr.it>",
        "https://github.com/EastmountLab/Fcitx5-TrongDong", argv[0], "trongdong");
    IBusEngineDesc* desc = ibus_engine_desc_new("trongdong", "Trong Dong",
                                                "Vietnamese input method", "vi", "GPL-3.0-or-later",
                                                "Kazoku <k4zoku@disr.it>", "fcitx-trongdong", "us");
    ibus_component_add_engine(component, desc);
    ibus_bus_register_component(bus, component);
    ibus_main();
    g_object_unref(factory);
    g_object_unref(component);
    g_object_unref(bus);
    return 0;
}
