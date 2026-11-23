#include "protocol.h"
#include "vendor/cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *json_to_alloced(cJSON *j)
{
    /* Compact (PrintUnformatted) keeps responses small. The returned buffer
     * is owned by cJSON's allocator (malloc by default) so free() is fine. */
    if (!j) return NULL;
    return cJSON_PrintUnformatted(j);
}

char *proto_encode_lease_response(const proto_lease_response_args *a)
{
    cJSON *root  = cJSON_CreateObject();
    cJSON *files = cJSON_CreateArray();
    cJSON *file0 = cJSON_CreateObject();
    cJSON *out   = cJSON_CreateObject();
    if (!root || !files || !file0 || !out) goto fail;

    char side_str[2] = { a->side, 0 };

    cJSON_AddStringToObject(root, "workunit_id",      a->workunit_id);
    cJSON_AddNumberToObject(root, "q_start",          (double)a->q_start);
    cJSON_AddNumberToObject(root, "q_range",          (double)a->q_range);
    cJSON_AddStringToObject(root, "side",             side_str);
    cJSON_AddNumberToObject(root, "lease_seconds",    (double)a->lease_seconds);
    cJSON_AddStringToObject(root, "siever",           a->siever);
    cJSON_AddStringToObject(root, "command_template", a->command_template);
    cJSON_AddStringToObject(root, "siever_args",      a->siever_args ? a->siever_args : "");
    cJSON_AddStringToObject(root, "gpu_args",         a->gpu_args    ? a->gpu_args    : "");
    if (a->block_members > 0)
        cJSON_AddNumberToObject(root, "block_members", (double)a->block_members);

    cJSON_AddStringToObject(file0, "name",   a->file_name);
    cJSON_AddStringToObject(file0, "sha256", a->file_sha256_hex);
    cJSON_AddStringToObject(file0, "url",    a->file_url);
    cJSON_AddItemToArray(files, file0); file0 = NULL; /* now owned by files */
    cJSON_AddItemToObject(root, "files", files); files = NULL;

    cJSON_AddStringToObject(out, "name",      a->output_name);
    cJSON_AddNumberToObject(out, "max_bytes", (double)a->output_max_bytes);
    cJSON_AddItemToObject(root, "output", out); out = NULL;

    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;

fail:
    if (file0) cJSON_Delete(file0);
    if (files) cJSON_Delete(files);
    if (out)   cJSON_Delete(out);
    if (root)  cJSON_Delete(root);
    return NULL;
}

static void copy_str_field(cJSON *root, const char *name,
                           char *buf, size_t buf_n)
{
    if (!buf || buf_n == 0) return;
    buf[0] = '\0';
    cJSON *v = cJSON_GetObjectItemCaseSensitive(root, name);
    if (v && cJSON_IsString(v) && v->valuestring) {
        snprintf(buf, buf_n, "%s", v->valuestring);
    }
}

int proto_decode_lease_request(const char *body, size_t body_len,
                               char *client_id_buf,      size_t client_id_buf_n,
                               char *client_version_buf, size_t client_version_buf_n,
                               char *class_buf,          size_t class_buf_n,
                               int *want_block, int64_t *block_max_members)
{
    if (want_block)         *want_block = 0;
    if (block_max_members)  *block_max_members = 0;
    cJSON *root = cJSON_ParseWithLength(body, body_len);
    if (!root) return -1;
    copy_str_field(root, "client_id",      client_id_buf,      client_id_buf_n);
    copy_str_field(root, "client_version", client_version_buf, client_version_buf_n);
    /* Absent on clients built before workunit classes existed; the caller
     * treats an empty class as "cpu", which is what those clients are. */
    copy_str_field(root, "class",          class_buf,          class_buf_n);
    if (want_block) {
        const cJSON *b = cJSON_GetObjectItemCaseSensitive(root, "block");
        *want_block = (cJSON_IsTrue(b) || (cJSON_IsNumber(b) && b->valuedouble > 0));
    }
    if (block_max_members) {
        const cJSON *m = cJSON_GetObjectItemCaseSensitive(root, "block_max_members");
        if (cJSON_IsNumber(m) && m->valuedouble > 0)
            *block_max_members = (int64_t)m->valuedouble;
    }
    cJSON_Delete(root);
    return 0;
}

char *proto_encode_lease_request(const char *client_id, const char *client_version,
                                 const char *class, int want_block,
                                 int64_t block_max_members)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "client_id",      client_id      ? client_id      : "");
    cJSON_AddStringToObject(root, "client_version", client_version ? client_version : "");
    cJSON_AddStringToObject(root, "class",          class          ? class          : "cpu");
    /* Emitted only when asked for, so the request a pre-block client sends is
     * byte-identical to what it sent before and an old server sees nothing new. */
    if (want_block) {
        cJSON_AddBoolToObject(root, "block", 1);
        if (block_max_members > 0)
            cJSON_AddNumberToObject(root, "block_max_members",
                                    (double)block_max_members);
    }
    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;
}

static void copy_str_field_into(cJSON *root, const char *name,
                                char *buf, size_t buf_n)
{
    if (!buf || buf_n == 0) return;
    buf[0] = '\0';
    cJSON *v = cJSON_GetObjectItemCaseSensitive(root, name);
    if (v && cJSON_IsString(v) && v->valuestring) {
        snprintf(buf, buf_n, "%s", v->valuestring);
    }
}

static int64_t copy_int_field(cJSON *root, const char *name, int64_t fallback)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(root, name);
    if (v && cJSON_IsNumber(v)) return (int64_t)v->valuedouble;
    return fallback;
}

/* ---- fields the client turns into filesystem paths ----------------------
 *
 * The client builds real paths out of some of these: file_sha256_hex names a
 * file in its cache and workunit_id names the siever's output file. Nothing
 * validated them, so a coordinator could send "../../foo" and reach any path
 * the worker can write. That is not theoretical -- ensure_file_cached unlinks
 * the cache path BEFORE it downloads anything, so a hostile lease deleted an
 * arbitrary file on every lease, without needing the download to succeed.
 *
 * Validating here rather than at each use site is deliberate: this is the one
 * choke point every lease field passes through, the caller already treats -1
 * as "malformed response, back off", and a new use site added later inherits
 * the guarantee instead of having to remember it.
 */
int proto_is_sha256_hex(const char *s)
{
    if (!s) return 0;
    size_t n = 0;
    for (; s[n]; n++) {
        if (n >= 64) return 0;
        if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'f')))
            return 0;
    }
    return n == 64;
}

/* A single path component: no separator, no "..", nothing a shell or a path
 * resolver treats specially. Deliberately a charset whitelist rather than a
 * blacklist of bad sequences -- the id format has already changed once (blocks
 * added a blk- prefix) and a whitelist stays correct when it changes again. */
static int is_safe_component(const char *s, size_t max_len)
{
    if (!s || !*s) return 0;
    if (s[0] == '-' || s[0] == '.') return 0;   /* flag-like / dotfile / ".." */
    size_t n = 0;
    for (; s[n]; n++) {
        if (n >= max_len) return 0;
        char c = s[n];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
        if (c == '.' && s[n + 1] == '.') return 0;
    }
    return 1;
}

int proto_decode_lease_response(const char *body, size_t body_len,
                                proto_lease_response_t *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_ParseWithLength(body, body_len);
    if (!root) return -1;

    copy_str_field_into(root, "workunit_id",      out->workunit_id,      sizeof(out->workunit_id));
    copy_str_field_into(root, "siever",           out->siever,           sizeof(out->siever));
    copy_str_field_into(root, "command_template", out->command_template, sizeof(out->command_template));
    copy_str_field_into(root, "siever_args",      out->siever_args,      sizeof(out->siever_args));
    /* Absent from servers predating the cuda engine; stays "" there, which is
     * exactly what a lasieve4 client wants anyway. Not a required field, so
     * its absence must not fail the decode. */
    copy_str_field_into(root, "gpu_args",         out->gpu_args,         sizeof(out->gpu_args));

    out->q_start       = copy_int_field(root, "q_start",       0);
    out->q_range       = copy_int_field(root, "q_range",       0);
    out->lease_seconds = copy_int_field(root, "lease_seconds", 0);
    /* Absent from servers predating blocks, and from ordinary leases on a
     * server that has them. Not required: 0 simply means "an ordinary
     * workunit", which is how every existing client already treats it. */
    out->block_members = copy_int_field(root, "block_members", 0);

    /* side is "a" or "r" */
    cJSON *side = cJSON_GetObjectItemCaseSensitive(root, "side");
    out->side = (side && cJSON_IsString(side) && side->valuestring && side->valuestring[0])
                ? side->valuestring[0] : '?';

    /* files[0] */
    cJSON *files = cJSON_GetObjectItemCaseSensitive(root, "files");
    if (files && cJSON_IsArray(files)) {
        cJSON *f0 = cJSON_GetArrayItem(files, 0);
        if (f0 && cJSON_IsObject(f0)) {
            copy_str_field_into(f0, "name",   out->file_name,        sizeof(out->file_name));
            copy_str_field_into(f0, "sha256", out->file_sha256_hex,  sizeof(out->file_sha256_hex));
            copy_str_field_into(f0, "url",    out->file_url,         sizeof(out->file_url));
        }
    }

    cJSON *output = cJSON_GetObjectItemCaseSensitive(root, "output");
    if (output && cJSON_IsObject(output)) {
        copy_str_field_into(output, "name", out->output_name, sizeof(out->output_name));
        out->output_max_bytes = copy_int_field(output, "max_bytes", 0);
    }

    cJSON_Delete(root);

    /* Required-field sanity check — caller can decide what to do. */
    if (out->workunit_id[0] == '\0' ||
        out->siever[0]      == '\0' ||
        out->file_sha256_hex[0] == '\0' ||
        out->file_url[0]    == '\0' ||
        out->output_name[0] == '\0') {
        return -1;
    }

    /* Shape checks on everything that becomes a path component. A real
     * coordinator always satisfies these; anything that does not is either
     * broken or hostile, and either way the client should back off rather
     * than act on it. */
    if (!proto_is_sha256_hex(out->file_sha256_hex))        return -1;
    if (!is_safe_component(out->workunit_id, sizeof(out->workunit_id) - 1))
        return -1;
    if (!is_safe_component(out->output_name, sizeof(out->output_name) - 1))
        return -1;
    if (!is_safe_component(out->file_name, sizeof(out->file_name) - 1) &&
        out->file_name[0] != '\0')
        return -1;

    return 0;
}

char *proto_encode_submit_response(int accepted,
                                   const char *verified_status,
                                   int64_t num_relations)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject  (root, "accepted",      accepted ? 1 : 0);
    cJSON_AddStringToObject(root, "verified",      verified_status ? verified_status : "skipped");
    cJSON_AddNumberToObject(root, "num_relations", (double)num_relations);
    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;
}

/* /renew has its own encoder rather than borrowing the submit one: the value
 * a client needs back is the lease window, and calling that "num_relations"
 * in the wire format would be actively misleading. */
char *proto_encode_renew_response(int accepted, int64_t lease_seconds)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject  (root, "accepted",      accepted ? 1 : 0);
    cJSON_AddStringToObject(root, "status",        accepted ? "renewed" : "declined");
    cJSON_AddNumberToObject(root, "lease_seconds", (double)lease_seconds);
    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;
}

char *proto_encode_release_request(const char *workunit_id, const char *client_id)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddStringToObject(root, "workunit_id", workunit_id ? workunit_id : "");
    cJSON_AddStringToObject(root, "client_id",   client_id   ? client_id   : "");
    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;
}

int proto_decode_release_request(const char *body, size_t body_len,
                                 char *workunit_id_buf, size_t workunit_id_buf_n,
                                 char *client_id_buf,   size_t client_id_buf_n)
{
    cJSON *root = cJSON_ParseWithLength(body, body_len);
    if (!root) return -1;
    copy_str_field(root, "workunit_id", workunit_id_buf, workunit_id_buf_n);
    copy_str_field(root, "client_id",   client_id_buf,   client_id_buf_n);
    cJSON_Delete(root);
    return 0;
}

char *proto_encode_health_response(int ok, const char *job_id,
                                   int64_t uptime_seconds)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON_AddBoolToObject  (root, "ok",             ok ? 1 : 0);
    cJSON_AddStringToObject(root, "job_id",         job_id ? job_id : "");
    cJSON_AddNumberToObject(root, "uptime_seconds", (double)uptime_seconds);
    char *s = json_to_alloced(root);
    cJSON_Delete(root);
    return s;
}
