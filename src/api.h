#ifndef SGR_API_H
#define SGR_API_H

#include <gio/gio.h>
#include <json-c/json.h>

typedef struct SgrApi SgrApi;

typedef struct {
    long status;
    struct json_object *json;
} SgrReply;

SgrApi *sgr_api_new(const char *origin, GError **error);
void sgr_api_free(SgrApi *api);
const char *sgr_api_origin(const SgrApi *api);
void sgr_api_clear_session(SgrApi *api);

SgrReply *sgr_api_login(SgrApi *api, const char *email, const char *password,
                        GCancellable *cancel, GError **error);
SgrReply *sgr_api_verify(SgrApi *api, const char *challenge, const char *code,
                         GCancellable *cancel, GError **error);
SgrReply *sgr_api_list(SgrApi *api, guint page, const char *search,
                       GCancellable *cancel, GError **error);
SgrReply *sgr_api_logout(SgrApi *api, GCancellable *cancel, GError **error);
void sgr_reply_free(gpointer data);

struct json_object *sgr_json_member(struct json_object *object, const char *key,
                                    enum json_type type);
const char *sgr_json_text(struct json_object *object, const char *key);

#endif
