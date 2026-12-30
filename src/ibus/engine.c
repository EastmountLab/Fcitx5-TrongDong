/* SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "engine.h"
#include "frontend/delivery_bridge.h"
#include "policy/runtime_c.h"
#include <ibus.h>
#include <string.h>

typedef struct _TdIbusEngine TdIbusEngine;
typedef struct _TdIbusEngineClass TdIbusEngineClass;
struct _TdIbusEngine {
    IBusEngine parent;
    TdEngine* policy;
    TdContext* context;
    TdDeliveryBridge* delivery;
    gchar* surrounding;
    guint cursor, anchor;
    guint64 revision, pending_request;
    TdPlan pending_plan;
    GQueue *echo, *held;
    TdConfig config;
    IBusPropList* properties;
    IBusConfig* ibus_config;
};
struct _TdIbusEngineClass {
    IBusEngineClass parent;
};
#define TD_TYPE_IBUS_ENGINE (td_ibus_engine_get_type())
#define TD_IBUS_ENGINE(o) ((TdIbusEngine*)(o))
G_DEFINE_TYPE(TdIbusEngine, td_ibus_engine, IBUS_TYPE_ENGINE)

static guint32 scalar_at(const gchar* s, gsize len, guint index, gsize* byte) {
    gsize i = 0;
    guint n = 0;
    while (i < len) {
        if (n++ == index) {
            *byte = i;
            return 1;
        }
        const guchar c = (guchar)s[i];
        i += c < 0x80 ? 1 : (c < 0xe0 ? 2 : (c < 0xf0 ? 3 : 4));
    }
    if (n == index) {
        *byte = len;
        return 1;
    }
    return 0;
}
static guint scalar_count(const gchar* s, gsize len) {
    gsize i = 0;
    guint n = 0;
    while (i < len) {
        const guchar c = (guchar)s[i];
        i += c < 0x80 ? 1 : (c < 0xe0 ? 2 : (c < 0xf0 ? 3 : 4));
        ++n;
    }
    return n;
}
static guint32 translate_key(guint keyval, guint state) {
    if (state & (IBUS_CONTROL_MASK | IBUS_MOD1_MASK | IBUS_SUPER_MASK))
        return TD_FLUSH;
    if (keyval == IBUS_KEY_Escape)
        return TD_ESCAPE;
    if (keyval == IBUS_KEY_BackSpace)
        return 8;
    return keyval >= 32 && keyval <= 126 ? keyval : TD_FLUSH;
}
static TdFrame make_frame(TdIbusEngine* self) {
    TdFrame f;
    f.app.data = NULL;
    f.app.len = 0;
    f.surrounding.data = self->surrounding ? self->surrounding : "";
    f.surrounding.len = strlen(f.surrounding.data);
    f.cursor = self->cursor;
    f.anchor = self->anchor;
    f.flags =
        TD_C_FOCUS | TD_C_PREEDIT | TD_C_SURROUNDING | TD_C_COMMIT_CURSOR | TD_C_DELETE_SELECTION;
    f.surrounding_revision = self->revision;
    return f;
}
static void queue_clear(GQueue* q) {
    while (!g_queue_is_empty(q))
        g_queue_pop_head(q);
}
static void update_preedit(IBusEngine* base, const TdPlan* p) {
    gchar* text = g_strndup(p->preedit, p->preedit_len);
    IBusText* t = ibus_text_new_from_string(text);
    ibus_engine_update_preedit_text(base, t, g_utf8_strlen(text, -1), p->preedit_len != 0);
    g_object_unref(t);
    g_free(text);
}
static void update_candidates(IBusEngine* base, const TdPlan* p) {
    IBusLookupTable* table = ibus_lookup_table_new(3, 0, FALSE, FALSE);
    g_object_ref_sink(table);
    gsize at = 0;
    while (at < p->suggestions_len) {
        gsize end = at;
        while (end < p->suggestions_len && p->suggestions[end] != '\n')
            ++end;
        gchar* item = g_strndup(p->suggestions + at, end - at);
        IBusText* t = ibus_text_new_from_string(item);
        ibus_lookup_table_append_candidate(table, t);
        g_object_unref(t);
        g_free(item);
        at = end < p->suggestions_len ? end + 1 : end;
    }
    ibus_engine_update_lookup_table(base, table, p->suggestions_len != 0);
    g_object_unref(table);
}
static gboolean mirror_edit(TdIbusEngine* self, const TdPlan* p) {
    const guint low = MIN(self->cursor, self->anchor), high = MAX(self->cursor, self->anchor);
    const guint start_index = p->replace_selection ? low : self->cursor - p->erase;
    const guint finish_index = p->replace_selection ? high : self->cursor + p->erase_after;
    gsize start = 0, finish = 0, len = strlen(self->surrounding ? self->surrounding : "");
    if (!scalar_at(self->surrounding ? self->surrounding : "", len, start_index, &start) ||
        !scalar_at(self->surrounding ? self->surrounding : "", len, finish_index, &finish) ||
        finish < start)
        return FALSE;
    gchar* next = g_malloc(start + p->commit_len + len - finish + 1);
    memcpy(next, self->surrounding, start);
    memcpy(next + start, p->commit, p->commit_len);
    memcpy(next + start + p->commit_len, self->surrounding + finish, len - finish);
    next[start + p->commit_len + len - finish] = 0;
    g_free(self->surrounding);
    self->surrounding = next;
    self->cursor = start_index + scalar_count(p->commit, p->commit_len);
    self->anchor = self->cursor;
    ++self->revision;
    return TRUE;
}
static gboolean apply_plan(IBusEngine* base, const TdPlan* p) {
    if (p->erase || p->erase_after)
        ibus_engine_delete_surrounding_text(base, -(gint)p->erase, p->erase + p->erase_after);
    if (p->commit_len) {
        gchar* text = g_strndup(p->commit, p->commit_len);
        IBusText* t = ibus_text_new_from_string(text);
        ibus_engine_commit_text(base, t);
        g_object_unref(t);
        g_free(text);
    }
    return TRUE;
}
static void config_load_int(IBusConfig* c, const gchar* name, guint8* out) {
    if (!c)
        return;
    GVariant* v = ibus_config_get_value(c, "engine/TrongDong", name);
    if (!v)
        return;
    if (g_variant_is_of_type(v, G_VARIANT_TYPE_INT32))
        *out = (guint8)g_variant_get_int32(v);
    else if (g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32))
        *out = (guint8)g_variant_get_uint32(v);
    g_variant_unref(v);
}
static void config_load_bool(IBusConfig* c, const gchar* name, guint8* out) {
    if (!c)
        return;
    GVariant* v = ibus_config_get_value(c, "engine/TrongDong", name);
    if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
        *out = g_variant_get_boolean(v);
    if (v)
        g_variant_unref(v);
}
static void config_save_int(IBusConfig* c, const gchar* name, guint8 value) {
    if (c)
        ibus_config_set_value(c, "engine/TrongDong", name, g_variant_new_int32(value));
}
static void config_save_bool(IBusConfig* c, const gchar* name, guint8 value) {
    if (c)
        ibus_config_set_value(c, "engine/TrongDong", name, g_variant_new_boolean(value != 0));
}

#if TD_WITH_EBPF || TD_WITH_UINPUT
static void queue_echo_utf8(TdIbusEngine* self, const gchar* text, gsize len) {
    for (gsize i = 0; i < len;) {
        const guchar c = (guchar)text[i];
        guint32 cp;
        gsize n = 1;
        if (c < 0x80)
            cp = c;
        else if (c < 0xe0) {
            cp = c & 31;
            n = 2;
        } else if (c < 0xf0) {
            cp = c & 15;
            n = 3;
        } else {
            cp = c & 7;
            n = 4;
        }
        for (gsize j = 1; j < n; ++j)
            cp = (cp << 6) | ((guchar)text[i + j] & 63);
        g_queue_push_tail(self->echo, GUINT_TO_POINTER(cp));
        i += n;
    }
}
#endif

#if TD_WITH_EBPF
static gboolean finish_ebpf(gpointer data);

typedef struct {
    TdIbusEngine* self;
    guint64 request;
    gint result;
} Completion;

static void ebpf_done(void* user, int result) {
    TdIbusEngine* self = TD_IBUS_ENGINE(user);
    Completion* c = g_new0(Completion, 1);
    c->self = g_object_ref(self);
    c->request = self->pending_request;
    c->result = result;
    g_main_context_invoke(NULL, finish_ebpf, c);
}
#endif

static void reset_engine(IBusEngine* base) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
#if TD_WITH_EBPF
    if (self->pending_request)
        td_delivery_bridge_cancel(self->delivery, self->pending_request);
#endif
    self->pending_request = 0;
    memset(&self->pending_plan, 0, sizeof self->pending_plan);
    queue_clear(self->echo);
    queue_clear(self->held);
    td_c_context_reset(self->context);
    TdPlan empty;
    memset(&empty, 0, sizeof empty);
    update_preedit(base, &empty);
    update_candidates(base, &empty);
}
static gboolean process_key(IBusEngine* base, guint keyval, guint state) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
    guint32 key =
        (keyval >= TD_SUGGEST_1 && keyval < TD_SUGGEST_END) ? keyval : translate_key(keyval, state);
    if (key == TD_FLUSH)
        return FALSE;
    if (!g_queue_is_empty(self->echo) && GPOINTER_TO_UINT(g_queue_peek_head(self->echo)) == key) {
        g_queue_pop_head(self->echo);
        return TRUE;
    }
    if (self->pending_request) {
        g_queue_push_tail(self->held, GUINT_TO_POINTER(keyval));
        return TRUE;
    }
    TdFrame f = make_frame(self);
    TdPlan p;
    memset(&p, 0, sizeof p);
    if (!td_c_step(self->policy, self->context, &f, key, &p) || !p.consume)
        return FALSE;
#if TD_WITH_EBPF
    if (p.from_ebpf && !p.surrounding_edit && !p.erase_after && !p.preedit_len) {
        guint64 req = td_delivery_bridge_next_request(self->delivery);
        self->pending_request = req;
        self->pending_plan = p;
        for (guint i = 0; i < p.erase; ++i)
            g_queue_push_tail(self->echo, GUINT_TO_POINTER(8));
        queue_echo_utf8(self, p.commit, p.commit_len);
        if (td_delivery_bridge_submit_ebpf(self->delivery, req, p.erase, p.commit, p.commit_len,
                                           ebpf_done, self,
                                           td_delivery_bridge_focus_generation(self->delivery)))
            return TRUE;
        self->pending_request = 0;
        memset(&self->pending_plan, 0, sizeof self->pending_plan);
        queue_clear(self->echo);
    }
#endif
#if TD_WITH_UINPUT
    if (p.from_uinput && !p.surrounding_edit && !p.erase_after && !p.preedit_len &&
        td_delivery_bridge_submit_uinput(self->delivery, p.erase, p.commit, p.commit_len,
                                         td_c_codec(self->policy, &f))) {
        for (guint i = 0; i < p.erase; ++i)
            g_queue_push_tail(self->echo, GUINT_TO_POINTER(8));
        queue_echo_utf8(self, p.commit, p.commit_len);
        return TRUE;
    }
#endif
    apply_plan(base, &p);
    if (p.erase || p.erase_after || p.commit_len)
        mirror_edit(self, &p);
    update_preedit(base, &p);
    update_candidates(base, &p);
    return TRUE;
}
static gboolean process_key_event(IBusEngine* base, guint keyval, guint keycode, guint state) {
    (void)keycode;
    if (state & IBUS_RELEASE_MASK)
        return FALSE;
    return process_key(base, keyval, state);
}
static void set_surrounding(IBusEngine* base, IBusText* text, guint cursor, guint anchor) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
    const gchar* value = ibus_text_get_text(text);
    g_free(self->surrounding);
    self->surrounding = g_strdup(value ? value : "");
    self->cursor = cursor;
    self->anchor = anchor;
    ++self->revision;
}
static void focus_in(IBusEngine* base) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
    td_delivery_bridge_start(self->delivery);
    td_delivery_bridge_set_active(self->delivery, TRUE);
    td_delivery_bridge_set_codec_policy(self->delivery, self->config.codec);
    ibus_engine_get_surrounding_text(base, NULL, NULL, NULL);
    if (self->properties)
        ibus_engine_register_properties(base, self->properties);
}
static void focus_out(IBusEngine* base) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
    td_delivery_bridge_set_active(self->delivery, FALSE);
    reset_engine(base);
}
static void enable_engine(IBusEngine* base) { focus_in(base); }
static void disable_engine(IBusEngine* base) { focus_out(base); }
static void candidate_clicked(IBusEngine* base, guint index, guint button, guint state) {
    (void)button;
    (void)state;
    if (index < 3)
        process_key(base, TD_SUGGEST_1 + index, 0);
}
static void property_activate(IBusEngine* base, const gchar* name, guint state) {
    TdIbusEngine* self = TD_IBUS_ENGINE(base);
    TdFrame f = make_frame(self);
    if (g_strcmp0(name, "mode") == 0) {
        guint8 mode = 0;
#if TD_WITH_EBPF
        mode = 2;
#elif TD_WITH_UINPUT
        mode = 2;
#endif
        td_c_choose_mode(self->policy, self->context, &f, state && mode ? mode : 0);
        self->config.mode = state && mode ? mode : 0;
        config_save_int(self->ibus_config, "mode", self->config.mode);
    } else if (g_strcmp0(name, "suggestions") == 0) {
        self->config.suggestions = state != 0;
        td_c_engine_configure(self->policy, &self->config);
        td_c_context_reset(self->context);
        config_save_bool(self->ibus_config, "suggestions", self->config.suggestions);
    }
}

#if TD_WITH_EBPF
static gboolean finish_ebpf(gpointer data) {
    Completion* c = data;
    TdIbusEngine* self = c->self;
    if (self->pending_request == c->request) {
        self->pending_request = 0;
        if (c->result != 0) {
            queue_clear(self->echo);
            apply_plan(IBUS_ENGINE(self), &self->pending_plan);
            mirror_edit(self, &self->pending_plan);
        } else
            mirror_edit(self, &self->pending_plan);
        update_preedit(IBUS_ENGINE(self), &self->pending_plan);
        update_candidates(IBUS_ENGINE(self), &self->pending_plan);
        memset(&self->pending_plan, 0, sizeof self->pending_plan);
        while (!g_queue_is_empty(self->held))
            process_key(IBUS_ENGINE(self), GPOINTER_TO_UINT(g_queue_pop_head(self->held)), 0);
    }
    g_object_unref(self);
    g_free(c);
    return G_SOURCE_REMOVE;
}
#endif

static void td_ibus_engine_finalize(GObject* object) {
    TdIbusEngine* self = TD_IBUS_ENGINE(object);
    reset_engine(IBUS_ENGINE(self));
    if (self->properties)
        g_object_unref(self->properties);
    if (self->ibus_config)
        g_object_unref(self->ibus_config);
    td_delivery_bridge_free(self->delivery);
    td_c_context_free(self->context);
    td_c_engine_free(self->policy);
    g_free(self->surrounding);
    g_queue_free(self->echo);
    g_queue_free(self->held);
    G_OBJECT_CLASS(td_ibus_engine_parent_class)->finalize(object);
}
static void td_ibus_engine_class_init(TdIbusEngineClass* klass) {
    GObjectClass* object = G_OBJECT_CLASS(klass);
    IBusEngineClass* engine = IBUS_ENGINE_CLASS(klass);
    object->finalize = td_ibus_engine_finalize;
    engine->process_key_event = process_key_event;
    engine->set_surrounding_text = set_surrounding;
    engine->focus_in = focus_in;
    engine->focus_out = focus_out;
    engine->enable = enable_engine;
    engine->disable = disable_engine;
    engine->reset = reset_engine;
    engine->candidate_clicked = candidate_clicked;
    engine->property_activate = property_activate;
}
static void td_ibus_engine_init(TdIbusEngine* self) {
    self->policy = td_c_engine_new();
    self->context = td_c_context_new();
    self->delivery = td_delivery_bridge_new();
    self->surrounding = g_strdup("");
    self->echo = g_queue_new();
    self->held = g_queue_new();
#if TD_WITH_EBPF
    self->config.mode = 2;
#elif TD_WITH_UINPUT
    self->config.mode = 2;
#else
    self->config.mode = 1;
#endif
    self->config.map = 0;
    self->config.restore = 1;
    self->config.modern = 1;
    self->ibus_config =
        ibus_config_new(ibus_service_get_connection(IBUS_SERVICE(self)), NULL, NULL);
    config_load_int(self->ibus_config, "mode", &self->config.mode);
    config_load_int(self->ibus_config, "map", &self->config.map);
    config_load_int(self->ibus_config, "codec", &self->config.codec);
    config_load_int(self->ibus_config, "pending", &self->config.pending);
    config_load_int(self->ibus_config, "spell", &self->config.spell);
    config_load_int(self->ibus_config, "restore", &self->config.restore);
    config_load_bool(self->ibus_config, "modern", &self->config.modern);
    config_load_bool(self->ibus_config, "grapheme", &self->config.grapheme);
    config_load_bool(self->ibus_config, "macros-auto", &self->config.macros_auto);
    config_load_bool(self->ibus_config, "suggestions", &self->config.suggestions);
    {
        guint8 max_mode = 1;
#if TD_WITH_EBPF || TD_WITH_UINPUT
        max_mode = 2;
#endif
#if TD_WITH_EBPF && TD_WITH_UINPUT
        max_mode = 3;
#endif
        if (self->config.mode > max_mode)
            self->config.mode = max_mode;
    }
    td_c_engine_configure(self->policy, &self->config);
    td_delivery_bridge_set_codec_policy(self->delivery, self->config.codec);
    self->properties = ibus_prop_list_new();
    IBusProperty* mode = ibus_property_new(
        "mode", PROP_TYPE_TOGGLE, ibus_text_new_from_string("Direct mode"), NULL, NULL, TRUE, TRUE,
        self->config.mode > 1 ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED, NULL);
    IBusProperty* suggestions = ibus_property_new(
        "suggestions", PROP_TYPE_TOGGLE, ibus_text_new_from_string("Suggestions"), NULL, NULL, TRUE,
        TRUE, self->config.suggestions ? PROP_STATE_CHECKED : PROP_STATE_UNCHECKED, NULL);
    ibus_prop_list_append(self->properties, mode);
    ibus_prop_list_append(self->properties, suggestions);
    g_object_unref(mode);
    g_object_unref(suggestions);
    g_object_ref_sink(self->properties);
}
IBusEngine* td_ibus_engine_new(const gchar* name, const gchar* path, GDBusConnection* connection) {
    return ibus_engine_new_with_type(TD_TYPE_IBUS_ENGINE, name, path, connection);
}
GType td_ibus_engine_type(void) { return TD_TYPE_IBUS_ENGINE; }
