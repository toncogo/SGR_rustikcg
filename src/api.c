#include "api.h"

#include <curl/curl.h>
#include <string.h>

struct SgrApi {
    CURL *handle;
    char *origin;
};

static char *parse_origin(const char *input)
{
    if ((!g_str_has_prefix(input, "https://") && !g_str_has_prefix(input, "http://")) ||
        strpbrk(input, "?#\\ \t\r\n")) {
        return NULL;
    }

    CURLU *url = curl_url();
    if (!url) return NULL;

    char *scheme = NULL;
    char *host = NULL;
    char *path = NULL;
    char *normalized = NULL;
    char *origin = NULL;

    if (curl_url_set(url, CURLUPART_URL, input, CURLU_DISALLOW_USER | CURLU_PATH_AS_IS) != CURLUE_OK ||
        curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) != CURLUE_OK ||
        curl_url_get(url, CURLUPART_HOST, &host, 0) != CURLUE_OK ||
        curl_url_get(url, CURLUPART_PATH, &path, 0) != CURLUE_OK) {
        goto done;
    }

    gboolean loopback = g_ascii_strcasecmp(host, "localhost") == 0 ||
                        strcmp(host, "127.0.0.1") == 0 || strcmp(host, "[::1]") == 0;
    if ((strcmp(scheme, "https") != 0 && !(strcmp(scheme, "http") == 0 && loopback)) ||
        strcmp(path, "/") != 0) {
        goto done;
    }

    if (curl_url_get(url, CURLUPART_URL, &normalized, CURLU_NO_DEFAULT_PORT) == CURLUE_OK) {
        origin = g_strndup(normalized, strlen(normalized) - 1);
    }

done:
    curl_free(normalized);
    curl_free(path);
    curl_free(host);
    curl_free(scheme);
    curl_url_cleanup(url);
    return origin;
}

SgrApi *sgr_api_new(const char *origin, GError **error)
{
    SgrApi *api = g_new0(SgrApi, 1);
    api->origin = parse_origin(origin);
    if (!api->origin) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
            "Informe uma origem HTTPS sem caminho. HTTP é aceito apenas em localhost.");
        g_free(api);
        return NULL;
    }

    api->handle = curl_easy_init();
    if (!api->handle) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Não foi possível iniciar a conexão.");
        g_free(api->origin);
        g_free(api);
        return NULL;
    }
    return api;
}

void sgr_api_free(SgrApi *api)
{
    curl_easy_cleanup(api->handle);
    g_free(api->origin);
    g_free(api);
}

const char *sgr_api_origin(const SgrApi *api)
{
    return api->origin;
}

void sgr_api_clear_session(SgrApi *api)
{
    curl_easy_setopt(api->handle, CURLOPT_COOKIELIST, "ALL");
}

struct json_object *sgr_json_member(struct json_object *object, const char *key,
                                    enum json_type type)
{
    struct json_object *value;
    if (!json_object_is_type(object, json_type_object) ||
        !json_object_object_get_ex(object, key, &value) ||
        !json_object_is_type(value, type)) {
        return NULL;
    }
    return value;
}

const char *sgr_json_text(struct json_object *object, const char *key)
{
    struct json_object *value = sgr_json_member(object, key, json_type_string);
    if (!value) return NULL;

    const char *text = json_object_get_string(value);
    return strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

void sgr_reply_free(gpointer data)
{
    SgrReply *reply = data;
    if (!reply) return;
    json_object_put(reply->json);
    g_free(reply);
}

static size_t receive_body(char *data, size_t size, size_t count, void *context)
{
    const size_t max_bytes = 128 * 1024;
    GString *buffer = context;

    if (size && count > (max_bytes - buffer->len) / size) return 0;
    size_t length = size * count;
    g_string_append_len(buffer, data, (gssize)length);
    return length;
}

static int cancel_transfer(void *context, curl_off_t download_total,
                           curl_off_t downloaded, curl_off_t upload_total,
                           curl_off_t uploaded)
{
    (void)download_total;
    (void)downloaded;
    (void)upload_total;
    (void)uploaded;
    return g_cancellable_is_cancelled(context) ? 1 : 0;
}

static gboolean append_header(struct curl_slist **headers, const char *header)
{
    struct curl_slist *list = curl_slist_append(*headers, header);
    if (!list) return FALSE;
    *headers = list;
    return TRUE;
}

static struct json_object *parse_reply(const GString *buffer, const char *content_type)
{
    const char expected[] = "application/json";
    size_t type_length = sizeof(expected) - 1;
    if (!content_type || g_ascii_strncasecmp(content_type, expected, type_length) != 0 ||
        (content_type[type_length] && content_type[type_length] != ';') ||
        !g_utf8_validate(buffer->str, (gssize)buffer->len, NULL)) {
        return NULL;
    }

    struct json_tokener *parser = json_tokener_new_ex(12);
    if (!parser) return NULL;
    /* json-c 0.18's strict mode can reject valid UTF-8 on signed-char platforms. */
    struct json_object *object = json_tokener_parse_ex(parser, buffer->str, (int)buffer->len);
    size_t end = json_tokener_get_parse_end(parser);
    while (end < buffer->len && strchr(" \t\r\n", buffer->str[end])) end++;
    if (json_tokener_get_error(parser) != json_tokener_success ||
        end != buffer->len || !json_object_is_type(object, json_type_object)) {
        json_object_put(object);
        object = NULL;
    }
    json_tokener_free(parser);
    return object;
}

static SgrReply *request(SgrApi *api, const char *path, const char *body,
                          GCancellable *cancel, GError **error)
{
    if (g_cancellable_set_error_if_cancelled(cancel, error)) return NULL;

    CURL *curl = api->handle;
    g_autofree char *url = g_strconcat(api->origin, path, NULL);
    g_autofree char *origin_header = g_strconcat("Origin: ", api->origin, NULL);
    GString *buffer = g_string_new(NULL);
    struct curl_slist *headers = NULL;
    SgrReply *reply = NULL;
    gboolean loopback_http = g_str_has_prefix(api->origin, "http://");

    if (!append_header(&headers, "Accept: application/json") ||
        (body && (!append_header(&headers, origin_header) ||
                  !append_header(&headers, "Content-Type: application/json")))) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Não foi possível preparar a solicitação.");
        goto done;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, "");
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 4000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 12000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, buffer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cancel_transfer);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel);
    if (loopback_http) curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
    if (body) curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);

    CURLcode result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        if (!g_cancellable_set_error_if_cancelled(cancel, error)) {
            const char *message = "Falha na comunicação com o RustikCG.";
            switch (result) {
            case CURLE_PEER_FAILED_VERIFICATION:
                message = "O certificado HTTPS da API não pôde ser validado.";
                break;
            case CURLE_OPERATION_TIMEDOUT:
                message = "A API demorou para responder. Tente novamente.";
                break;
            case CURLE_COULDNT_RESOLVE_HOST:
            case CURLE_COULDNT_CONNECT:
                message = "Não foi possível conectar à API. Verifique o servidor.";
                break;
            default:
                break;
            }
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, message);
        }
        goto done;
    }

    reply = g_new0(SgrReply, 1);
    char *content_type = NULL;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &reply->status);
    curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &content_type);
    reply->json = parse_reply(buffer, content_type);

done:
    curl_easy_reset(curl);
    curl_slist_free_all(headers);
    g_string_free(buffer, TRUE);
    return reply;
}

static SgrReply *post_pair(SgrApi *api, const char *path,
                           const char *key1, const char *value1,
                           const char *key2, const char *value2,
                           GCancellable *cancel, GError **error)
{
    struct json_object *data = json_object_new_object();
    json_object_object_add(data, key1, json_object_new_string(value1));
    json_object_object_add(data, key2, json_object_new_string(value2));
    const char *body = json_object_to_json_string_ext(data, JSON_C_TO_STRING_PLAIN);
    SgrReply *reply = request(api, path, body, cancel, error);
    json_object_put(data);
    return reply;
}

SgrReply *sgr_api_login(SgrApi *api, const char *email, const char *password,
                        GCancellable *cancel, GError **error)
{
    sgr_api_clear_session(api);
    return post_pair(api, "/api/auth/login", "email", email, "password", password, cancel, error);
}

SgrReply *sgr_api_verify(SgrApi *api, const char *challenge, const char *code,
                         GCancellable *cancel, GError **error)
{
    return post_pair(api, "/api/auth/login/2fa", "mfaToken", challenge, "code", code, cancel, error);
}

SgrReply *sgr_api_list(SgrApi *api, guint page, const char *search,
                       GCancellable *cancel, GError **error)
{
    char *escaped = curl_easy_escape(api->handle, search, 0);
    if (!escaped) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Não foi possível preparar a busca.");
        return NULL;
    }

    g_autofree char *path = g_strdup_printf("/api/users/admin/v1?page=%u&q=%s", page, escaped);
    curl_free(escaped);
    return request(api, path, NULL, cancel, error);
}

SgrReply *sgr_api_logout(SgrApi *api, GCancellable *cancel, GError **error)
{
    SgrReply *reply = request(api, "/api/auth/logout", "{}", cancel, error);
    sgr_api_clear_session(api);
    return reply;
}
