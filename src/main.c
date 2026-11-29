#include "api.h"

#include <curl/curl.h>
#include <gtk/gtk.h>
#include <string.h>

enum { COL_NAME, COL_EMAIL, COL_ROLE, COL_VERIFIED, N_COLUMNS };

typedef enum { LOGIN, VERIFY_CODE, LIST_USERS, LOGOUT } Operation;

typedef struct {
    Operation operation;
    char *first;
    char *second;
    guint page;
} Job;

typedef struct {
    GtkApplication *application;
    GtkWidget *window;
    GtkWidget *screens;
    GtkWidget *login_fields;
    GtkWidget *code_fields;
    GtkWidget *email;
    GtkWidget *password;
    GtkWidget *code;
    GtkWidget *code_hint;
    GtkWidget *login_status;
    GtkWidget *operator_name;
    GtkWidget *search;
    GtkWidget *search_bar;
    GtkWidget *logout;
    GtkWidget *counts[3];
    GtkWidget *dashboard_status;
    GtkWidget *page_label;
    GtkWidget *previous;
    GtkWidget *next;
    GtkListStore *users;
    SgrApi *api;
    GCancellable *cancel;
    char *challenge;
    char *active_search;
    guint page;
    gboolean has_next;
    gboolean busy;
    gboolean in_dashboard;
    gboolean closing;
} App;

static void start_job(App *app, Operation operation, const char *first,
                      const char *second, guint page);

static const char theme[] =
    ".app { background: #f6f3ec; color: #272d25; }"
    ".brand { background: #26382f; color: #f8f3e8; padding: 36px; }"
    ".brand-name { font-family: serif; font-size: 34px; font-weight: bold; }"
    ".brand-detail { color: #d3dcd4; }"
    ".heading { font-family: serif; font-size: 29px; font-weight: bold; }"
    ".muted { color: #4f6057; }"
    ".status { color: #823d29; }"
    ".action { background-image: none; background-color: #456653; color: white;"
    "          border-color: #456653; text-shadow: none; font-weight: bold; }"
    ".action:hover { background-color: #365443; }"
    ".action:disabled { background-color: #707d75; }"
    ".tile { background: #fffdf8; border: 1px solid #dcded4;"
    "        border-top: 3px solid #778b71; border-radius: 6px; padding: 14px; }"
    ".count { font-family: serif; font-size: 27px; font-weight: bold; }"
    ".data-table { border: 1px solid #dcded4; border-radius: 5px; background: #fffdf8; }";

static GtkWidget *label(const char *text, const char *style)
{
    GtkWidget *widget = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(widget), 0.0f);
    if (style) gtk_style_context_add_class(gtk_widget_get_style_context(widget), style);
    return widget;
}

static GtkWidget *button(const char *text, gboolean primary)
{
    GtkWidget *widget = gtk_button_new_with_label(text);
    if (primary) gtk_style_context_add_class(gtk_widget_get_style_context(widget), "action");
    return widget;
}

static void add(GtkWidget *box, GtkWidget *child)
{
    gtk_box_pack_start(GTK_BOX(box), child, FALSE, FALSE, 0);
}

static void pad(GtkWidget *widget, int amount)
{
    gtk_widget_set_margin_top(widget, amount);
    gtk_widget_set_margin_bottom(widget, amount);
    gtk_widget_set_margin_start(widget, amount);
    gtk_widget_set_margin_end(widget, amount);
}

static void set_text(GtkWidget *widget, const char *text)
{
    gtk_label_set_text(GTK_LABEL(widget), text);
}

static const char *entry_text(GtkWidget *entry)
{
    return gtk_entry_get_text(GTK_ENTRY(entry));
}

static void clear_entry(GtkWidget *entry)
{
    gtk_entry_set_text(GTK_ENTRY(entry), "");
}

static GtkWidget *input(GtkWidget *group, const char *caption, int max_length)
{
    GtkWidget *caption_label = label("", NULL);
    gtk_label_set_text_with_mnemonic(GTK_LABEL(caption_label), caption);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_max_length(GTK_ENTRY(entry), max_length);
    gtk_label_set_mnemonic_widget(GTK_LABEL(caption_label), entry);
    add(group, caption_label);
    add(group, entry);
    return entry;
}

static void clear_private_text(char **value)
{
    if (!*value) return;
    volatile char *bytes = *value;
    for (size_t i = 0, length = strlen(*value); i < length; i++) bytes[i] = '\0';
    g_clear_pointer(value, g_free);
}

static void show_login(App *app, const char *message)
{
    sgr_api_clear_session(app->api);
    clear_private_text(&app->challenge);
    clear_entry(app->password);
    clear_entry(app->code);
    clear_entry(app->search);
    gtk_list_store_clear(app->users);
    for (size_t i = 0; i < G_N_ELEMENTS(app->counts); i++) set_text(app->counts[i], "—");
    set_text(app->operator_name, "");
    app->in_dashboard = FALSE;
    app->page = 1;
    app->has_next = FALSE;
    g_clear_pointer(&app->active_search, g_free);
    gtk_widget_show(app->login_fields);
    gtk_widget_hide(app->code_fields);
    gtk_stack_set_visible_child_name(GTK_STACK(app->screens), "login");
    set_text(app->login_status, message);
    gtk_widget_grab_focus(app->email);
}

static void set_busy(App *app, gboolean busy)
{
    app->busy = busy;
    gtk_widget_set_sensitive(app->login_fields, !busy);
    gtk_widget_set_sensitive(app->code_fields, !busy);
    gtk_widget_set_sensitive(app->search_bar, !busy);
    gtk_widget_set_sensitive(app->logout, !busy);
    gtk_widget_set_sensitive(app->previous, !busy && app->page > 1);
    gtk_widget_set_sensitive(app->next, !busy && app->has_next);
}

static void job_free(gpointer context)
{
    Job *job = context;
    if (job->operation == VERIFY_CODE) clear_private_text(&job->first);
    if (job->operation == LOGIN || job->operation == VERIFY_CODE) clear_private_text(&job->second);
    g_free(job->first);
    g_free(job->second);
    g_free(job);
}

static void app_free(gpointer context)
{
    App *app = context;
    clear_private_text(&app->challenge);
    g_free(app->active_search);
    g_object_unref(app->cancel);
    g_object_unref(app->users);
    g_free(app);
}

static void window_destroyed(GtkWidget *window, gpointer context)
{
    (void)window;
    App *app = context;
    app->closing = TRUE;
    g_cancellable_cancel(app->cancel);
}

static void run_job(GTask *task, gpointer source, gpointer context, GCancellable *cancel)
{
    App *app = g_object_get_data(G_OBJECT(source), "sgr-app");
    Job *job = context;
    GError *error = NULL;
    SgrReply *reply = NULL;
    switch (job->operation) {
    case LOGIN:
        reply = sgr_api_login(app->api, job->first, job->second, cancel, &error);
        break;
    case VERIFY_CODE:
        reply = sgr_api_verify(app->api, job->first, job->second, cancel, &error);
        break;
    case LIST_USERS:
        reply = sgr_api_list(app->api, job->page, job->first, cancel, &error);
        break;
    case LOGOUT:
        reply = sgr_api_logout(app->api, cancel, &error);
        break;
    }

    if (error) g_task_return_error(task, error);
    else g_task_return_pointer(task, reply, sgr_reply_free);
}

static gboolean render_accounts(App *app, struct json_object *response, const Job *job)
{
    const char *keys[] = {"registered", "verified", "administrators"};
    struct json_object *summary = sgr_json_member(response, "summary", json_type_object);
    struct json_object *operator = sgr_json_member(response, "operator", json_type_object);
    struct json_object *users = sgr_json_member(response, "users", json_type_array);
    struct json_object *page = sgr_json_member(response, "page", json_type_int);
    struct json_object *has_next = sgr_json_member(response, "hasNext", json_type_boolean);
    const char *name = sgr_json_text(operator, "name");
    if (!name || !users || !page || !has_next || json_object_get_int64(page) != job->page) return FALSE;

    int64_t counts[3];
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
        struct json_object *value = sgr_json_member(summary, keys[i], json_type_int);
        if (!value || json_object_get_int64(value) < 0) return FALSE;
        counts[i] = json_object_get_int64(value);
    }

    typedef struct {
        const char *name, *email, *role, *verification;
    } UserRow;
    UserRow rows[25];
    size_t length = json_object_array_length(users);
    if (length > G_N_ELEMENTS(rows)) return FALSE;

    for (size_t i = 0; i < length; i++) {
        struct json_object *row = json_object_array_get_idx(users, i);
        rows[i].name = sgr_json_text(row, "name");
        rows[i].email = sgr_json_text(row, "email");
        const char *role = sgr_json_text(row, "role");
        struct json_object *verified = sgr_json_member(row, "emailVerified", json_type_boolean);
        if (!rows[i].name || !rows[i].email || !role || !verified) return FALSE;
        if (strcmp(role, "ADMIN") == 0) rows[i].role = "Administrador";
        else if (strcmp(role, "USER") == 0) rows[i].role = "Cliente";
        else rows[i].role = role;
        rows[i].verification = json_object_get_boolean(verified) ? "Confirmado" : "Pendente";
    }

    gtk_list_store_clear(app->users);
    for (size_t i = 0; i < length; i++) {
        GtkTreeIter iter;
        gtk_list_store_insert_with_values(app->users, &iter, -1,
            COL_NAME, rows[i].name, COL_EMAIL, rows[i].email,
            COL_ROLE, rows[i].role, COL_VERIFIED, rows[i].verification, -1);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(counts); i++) {
        g_autofree char *count = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)counts[i]);
        set_text(app->counts[i], count);
    }

    set_text(app->operator_name, name);
    app->page = job->page;
    app->has_next = json_object_get_boolean(has_next);
    g_free(app->active_search);
    app->active_search = g_strdup(job->first);
    g_autofree char *page_text = g_strdup_printf("Página %u", app->page);
    set_text(app->page_label, page_text);
    set_text(app->dashboard_status, length ? "" : "Nenhum usuário encontrado nesta página.");
    if (!app->in_dashboard) {
        app->in_dashboard = TRUE;
        gtk_stack_set_visible_child_name(GTK_STACK(app->screens), "dashboard");
        gtk_widget_grab_focus(app->search);
    }
    return TRUE;
}

static const char *reply_error(const SgrReply *reply, const GError *error)
{
    if (error) return error->message;
    if (!reply) return "A API retornou uma resposta inesperada.";
    if (reply->status >= 500) return "O serviço RustikCG está indisponível. Tente novamente em instantes.";
    if (reply->status == 404) return "A rota não está disponível. Verifique se a integração foi instalada na API.";
    if (reply->status >= 400) {
        const char *message = sgr_json_text(reply->json, "message");
        if (message && *message && strlen(message) < 480) return message;
    }
    return "A API retornou uma resposta inesperada.";
}

static void apply_login_reply(App *app, const Job *job, const SgrReply *reply)
{
    if (job->operation == LOGIN) {
        struct json_object *mfa = sgr_json_member(reply->json, "requires2FA", json_type_boolean);
        if (mfa && json_object_get_boolean(mfa)) {
            const char *token = sgr_json_text(reply->json, "mfaToken");
            const char *method = sgr_json_text(reply->json, "method");
            if (token && *token && strlen(token) <= 2048 && method &&
                (strcmp(method, "EMAIL") == 0 || strcmp(method, "TOTP") == 0)) {
                clear_private_text(&app->challenge);
                app->challenge = g_strdup(token);
                set_text(app->code_hint, strcmp(method, "EMAIL") == 0
                    ? "Digite o código enviado para o seu e-mail."
                    : "Digite o código do seu aplicativo autenticador.");
                gtk_widget_hide(app->login_fields);
                gtk_widget_show(app->code_fields);
                set_text(app->login_status, "");
                gtk_widget_grab_focus(app->code);
                return;
            }
        }
    }

    if (g_strcmp0(sgr_json_text(reply->json, "status"), "AUTHENTICATED") == 0) {
        clear_private_text(&app->challenge);
        start_job(app, LIST_USERS, "", NULL, 1);
    } else {
        show_login(app, "A API retornou uma resposta de login inesperada.");
    }
}

static void job_finished(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    App *app = g_object_get_data(source, "sgr-app");
    GTask *task = G_TASK(result);
    const Job *job = g_task_get_task_data(task);
    g_autoptr(GError) error = NULL;
    SgrReply *reply = g_task_propagate_pointer(task, &error);

    if (!app->closing) {
        set_busy(app, FALSE);
        gboolean ok = reply && reply->status == 200 && reply->json;
        const char *message = reply_error(reply, error);
        switch (job->operation) {
        case LOGIN:
        case VERIFY_CODE:
            if (ok) {
                apply_login_reply(app, job, reply);
            } else if (job->operation == VERIFY_CODE && reply &&
                g_strcmp0(sgr_json_text(reply->json, "error"), "MFA_CHALLENGE_INVALID") == 0) {
                show_login(app, message);
            } else {
                set_text(app->login_status, message);
                gtk_widget_grab_focus(job->operation == LOGIN ? app->password : app->code);
            }
            break;
        case LIST_USERS:
            if (ok && render_accounts(app, reply->json, job)) {
                set_busy(app, FALSE);
            } else if (!app->in_dashboard || (reply && (reply->status == 401 || reply->status == 403))) {
                show_login(app, message);
            } else {
                set_text(app->dashboard_status, message);
            }
            break;
        case LOGOUT:
            show_login(app, ok ? "Sessão encerrada."
                : "A sessão foi limpa neste aplicativo. A API não confirmou a saída.");
            break;
        }
    }
    sgr_reply_free(reply);
    g_application_release(G_APPLICATION(app->application));
}

static void start_job(App *app, Operation operation, const char *first,
                      const char *second, guint page)
{
    if (app->busy) return;
    Job *job = g_new0(Job, 1);
    job->operation = operation;
    job->first = g_strdup(first);
    job->second = g_strdup(second);
    job->page = page;

    set_busy(app, TRUE);
    GtkWidget *status = app->in_dashboard ? app->dashboard_status : app->login_status;
    set_text(status, operation == LIST_USERS ? "Carregando usuários…" : "Aguarde…");
    g_application_hold(G_APPLICATION(app->application));
    GTask *task = g_task_new(app->window, app->cancel, job_finished, NULL);
    g_task_set_task_data(task, job, job_free);
    g_task_run_in_thread(task, run_job);
    g_object_unref(task);
}

static void login_clicked(GtkWidget *widget, gpointer context)
{
    (void)widget;
    App *app = context;
    if (app->busy) return;
    g_autofree char *email = g_strdup(entry_text(app->email));
    g_strstrip(email);
    const char *password = entry_text(app->password);
    if (!*email || !*password) {
        set_text(app->login_status, "Informe o e-mail e a senha.");
        return;
    }
    start_job(app, LOGIN, email, password, 0);
    clear_entry(app->password);
}

static void verify_clicked(GtkWidget *widget, gpointer context)
{
    (void)widget;
    App *app = context;
    if (app->busy || !app->challenge) return;
    const char *code = entry_text(app->code);
    if (strlen(code) != 6 || strspn(code, "0123456789") != 6) {
        set_text(app->login_status, "Informe o código de seis dígitos.");
        return;
    }
    start_job(app, VERIFY_CODE, app->challenge, code, 0);
    clear_entry(app->code);
}

static void back_clicked(GtkWidget *widget, gpointer context)
{
    (void)widget;
    App *app = context;
    if (!app->busy) show_login(app, "");
}

static void search_clicked(GtkWidget *widget, gpointer context)
{
    (void)widget;
    App *app = context;
    start_job(app, LIST_USERS, entry_text(app->search), NULL, 1);
}

static void page_clicked(GtkWidget *widget, gpointer context)
{
    App *app = context;
    if (widget == app->previous && app->page > 1) {
        start_job(app, LIST_USERS, app->active_search, NULL, app->page - 1);
    } else if (widget == app->next && app->has_next && app->page < G_MAXUINT) {
        start_job(app, LIST_USERS, app->active_search, NULL, app->page + 1);
    }
}

static void logout_clicked(GtkWidget *widget, gpointer context)
{
    (void)widget;
    start_job(context, LOGOUT, NULL, NULL, 0);
}

static GtkWidget *build_login(App *app)
{
    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *brand = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(brand), "brand");
    gtk_widget_set_size_request(brand, 265, -1);
    GtkWidget *brand_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(brand_text, GTK_ALIGN_CENTER);
    add(brand_text, label("RustikCG", "brand-name"));
    add(brand_text, label("Sistema de gestão", "brand-detail"));
    gtk_box_pack_start(GTK_BOX(brand), brand_text, TRUE, TRUE, 0);
    add(layout, brand);

    GtkWidget *form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_valign(form, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(form, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(form, 325, -1);
    pad(form, 20);
    gtk_box_pack_start(GTK_BOX(layout), form, TRUE, TRUE, 0);
    add(form, label("Acesso administrativo", "heading"));
    GtkWidget *origin = label(sgr_api_origin(app->api), "muted");
    gtk_label_set_ellipsize(GTK_LABEL(origin), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_tooltip_text(origin, sgr_api_origin(app->api));
    add(form, origin);

    app->login_fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    app->email = input(app->login_fields, "_E-mail", 254);
    gtk_entry_set_input_purpose(GTK_ENTRY(app->email), GTK_INPUT_PURPOSE_EMAIL);
    app->password = input(app->login_fields, "_Senha", 128);
    gtk_entry_set_visibility(GTK_ENTRY(app->password), FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(app->password), GTK_INPUT_PURPOSE_PASSWORD);
    GtkWidget *sign_in = button("Entrar", TRUE);
    add(app->login_fields, sign_in);
    g_signal_connect(sign_in, "clicked", G_CALLBACK(login_clicked), app);
    g_signal_connect(app->password, "activate", G_CALLBACK(login_clicked), app);
    add(form, app->login_fields);

    app->code_fields = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
    app->code_hint = label("", "muted");
    gtk_label_set_line_wrap(GTK_LABEL(app->code_hint), TRUE);
    add(app->code_fields, app->code_hint);
    app->code = input(app->code_fields, "_Código de verificação", 6);
    gtk_entry_set_input_purpose(GTK_ENTRY(app->code), GTK_INPUT_PURPOSE_DIGITS);
    GtkWidget *verify = button("Confirmar código", TRUE);
    GtkWidget *back = button("Voltar", FALSE);
    add(app->code_fields, verify);
    add(app->code_fields, back);
    g_signal_connect(verify, "clicked", G_CALLBACK(verify_clicked), app);
    g_signal_connect(app->code, "activate", G_CALLBACK(verify_clicked), app);
    g_signal_connect(back, "clicked", G_CALLBACK(back_clicked), app);
    add(form, app->code_fields);

    app->login_status = label("", "status");
    gtk_label_set_line_wrap(GTK_LABEL(app->login_status), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(app->login_status), 40);
    add(form, app->login_status);
    return layout;
}

static GtkWidget *build_table(App *app)
{
    app->users = gtk_list_store_new(N_COLUMNS, G_TYPE_STRING, G_TYPE_STRING,
                                   G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget *table = gtk_tree_view_new_with_model(GTK_TREE_MODEL(app->users));
    const char *columns[] = {"Nome", "E-mail", "Perfil", "Verificação do e-mail"};
    for (size_t i = 0; i < G_N_ELEMENTS(columns); i++) {
        GtkCellRenderer *cell = gtk_cell_renderer_text_new();
        g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 8, NULL);
        GtkTreeViewColumn *column = gtk_tree_view_column_new_with_attributes(
            columns[i], cell, "text", (int)i, NULL);
        gtk_tree_view_column_set_resizable(column, TRUE);
        gtk_tree_view_column_set_expand(column, i == COL_NAME || i == COL_EMAIL);
        gtk_tree_view_append_column(GTK_TREE_VIEW(table), column);
    }
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
                                  GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), table);
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "data-table");
    return scroll;
}

static GtkWidget *build_dashboard(App *app)
{
    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    pad(layout, 24);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    add(head, label("Usuários", "heading"));
    app->operator_name = label("", "muted");
    gtk_label_set_ellipsize(GTK_LABEL(app->operator_name), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(app->operator_name), 1.0f);
    gtk_box_pack_start(GTK_BOX(head), app->operator_name, TRUE, TRUE, 0);
    app->logout = button("Sair", FALSE);
    g_signal_connect(app->logout, "clicked", G_CALLBACK(logout_clicked), app);
    add(head, app->logout);
    add(layout, head);

    GtkWidget *summary = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(summary), TRUE);
    const char *titles[] = {"Cadastrados", "E-mails confirmados", "Administradores"};
    for (size_t i = 0; i < G_N_ELEMENTS(titles); i++) {
        GtkWidget *tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_style_context_add_class(gtk_widget_get_style_context(tile), "tile");
        add(tile, label(titles[i], "muted"));
        app->counts[i] = label("—", "count");
        add(tile, app->counts[i]);
        gtk_box_pack_start(GTK_BOX(summary), tile, TRUE, TRUE, 0);
    }
    add(layout, summary);

    app->search_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->search = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(app->search), "Buscar por nome ou e-mail");
    gtk_entry_set_max_length(GTK_ENTRY(app->search), 254);
    gtk_box_pack_start(GTK_BOX(app->search_bar), app->search, TRUE, TRUE, 0);
    GtkWidget *search = button("Buscar", TRUE);
    g_signal_connect(search, "clicked", G_CALLBACK(search_clicked), app);
    g_signal_connect(app->search, "activate", G_CALLBACK(search_clicked), app);
    add(app->search_bar, search);
    add(layout, app->search_bar);

    gtk_box_pack_start(GTK_BOX(layout), build_table(app), TRUE, TRUE, 0);

    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->dashboard_status = label("", "status");
    gtk_label_set_line_wrap(GTK_LABEL(app->dashboard_status), TRUE);
    gtk_box_pack_start(GTK_BOX(footer), app->dashboard_status, TRUE, TRUE, 0);
    app->previous = button("Anterior", FALSE);
    app->next = button("Próxima", FALSE);
    app->page_label = label("Página 1", "muted");
    g_signal_connect(app->previous, "clicked", G_CALLBACK(page_clicked), app);
    g_signal_connect(app->next, "clicked", G_CALLBACK(page_clicked), app);
    add(footer, app->previous);
    add(footer, app->page_label);
    add(footer, app->next);
    add(layout, footer);
    return layout;
}

static void activate(GtkApplication *application, gpointer context)
{
    SgrApi *api = context;
    GtkWindow *existing = gtk_application_get_active_window(application);
    if (existing) {
        gtk_window_present(existing);
        return;
    }

    App *app = g_new0(App, 1);
    app->application = application;
    app->api = api;
    app->cancel = g_cancellable_new();
    app->window = gtk_application_window_new(application);
    gtk_window_set_title(GTK_WINDOW(app->window), "RustikCG — Sistema de Gestão");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 960, 620);
    gtk_widget_set_size_request(app->window, 720, 480);
    g_object_set_data_full(G_OBJECT(app->window), "sgr-app", app, app_free);
    g_signal_connect(app->window, "destroy", G_CALLBACK(window_destroyed), app);

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider, theme, -1, NULL);
    gtk_style_context_add_provider_for_screen(gtk_widget_get_screen(app->window),
        GTK_STYLE_PROVIDER(provider), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    gtk_style_context_add_class(gtk_widget_get_style_context(app->window), "app");

    app->screens = gtk_stack_new();
    gtk_stack_set_homogeneous(GTK_STACK(app->screens), FALSE);
    gtk_stack_add_named(GTK_STACK(app->screens), build_login(app), "login");
    gtk_stack_add_named(GTK_STACK(app->screens), build_dashboard(app), "dashboard");
    gtk_container_add(GTK_CONTAINER(app->window), app->screens);
    gtk_widget_show_all(app->window);
    show_login(app, "");
    set_busy(app, FALSE);
}

int main(int argc, char **argv)
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        g_printerr("Não foi possível iniciar a comunicação com a API.\n");
        return 1;
    }

    const char *origin = g_getenv("RUSTIKCG_API_ORIGIN");
    if (!origin || !*origin) origin = "http://localhost:8080";
    g_autoptr(GError) error = NULL;
    SgrApi *api = sgr_api_new(origin, &error);
    if (!api) {
        g_printerr("%s\n", error->message);
        curl_global_cleanup();
        return 1;
    }

    GtkApplication *application = gtk_application_new("br.com.rustikcg.sgr",
                                                       G_APPLICATION_NON_UNIQUE);
    g_signal_connect(application, "activate", G_CALLBACK(activate), api);
    int status = g_application_run(G_APPLICATION(application), argc, argv);
    g_object_unref(application);
    sgr_api_free(api);
    curl_global_cleanup();
    return status;
}
