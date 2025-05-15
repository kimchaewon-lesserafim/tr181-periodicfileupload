/****************************************************************************
**
** SPDX-License-Identifier: BSD-2-Clause-Patent
**
** SPDX-FileCopyrightText: Copyright (c) 2025 SoftAtHome
**
** Redistribution and use in source and binary forms, with or without modification,
** are permitted provided that the following conditions are met:
**
** 1. Redistributions of source code must retain the above copyright notice,
** this list of conditions and the following disclaimer.
**
** 2. Redistributions in binary form must reproduce the above copyright notice,
** this list of conditions and the following disclaimer in the documentation
** and/or other materials provided with the distribution.
**
** Subject to the terms and conditions of this license, each copyright holder
** and contributor hereby grants to those receiving rights under this license
** a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable
** (except for failure to satisfy the conditions of this license) patent license
** to make, have made, use, offer to sell, sell, import, and otherwise transfer
** this software, where such license applies only to those patent claims, already
** acquired or hereafter acquired, licensable by such copyright holder or contributor
** that are necessarily infringed by:
**
** (a) their Contribution(s) (the licensed copyrights of copyright holders and
** non-copyrightable additions of contributors, in source or binary form) alone;
** or
**
** (b) combination of their Contribution(s) with the work of authorship to which
** such Contribution(s) was added by such copyright holder or contributor, if,
** at the time the Contribution is added, such addition causes such combination
** to be necessarily infringed. The patent license shall not apply to any other
** combinations which include the Contribution.
**
** Except as expressly stated above, no rights or licenses from any copyright
** holder or contributor is granted under this license, whether expressly, by
** implication, estoppel or otherwise.
**
** DISCLAIMER
**
** THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
** AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
** IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
** ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE
** LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
** DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
** SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
** CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
** OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE
** USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**
****************************************************************************/

#define _GNU_SOURCE

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <amxc/amxc.h>
#include <amxc/amxc_macros.h>
#include <amxp/amxp.h>
#include <amxo/amxo.h>
#include <amxd/amxd_types.h>
#include <amxb/amxb.h>
#include <debug/sahtrace.h>
#include <debug/sahtrace_macros.h>
#include <filetransfer/filetransfer.h>
#include "libperiodicfileupload.h"
#include "periodicfileupload.h"

#define ME "libperiodicup"
#define str_empty(str) (str == NULL || str[0] == '\0')

static amxc_llist_t* _files = NULL;
static amxo_parser_t* _parser = NULL;

static inline amxb_bus_ctx_t* get_periodicfileupload_bus(void) {
    return amxb_be_who_has("FileTransfer.");
}

static void fd_monitored_cb(int fd, UNUSED void* priv) {
    ftx_fd_event_handler(fd);
}

static int connection_cb(int fd, bool add) {
    int rv = 0;

    if(add) {
        rv = amxo_connection_add(_parser, fd, fd_monitored_cb, NULL, AMXO_LISTEN, NULL);
    } else {
        rv = amxo_connection_remove(_parser, fd);
    }
    return rv;
}

static pfu_file_t* get_file_by_id(const char* id) {
    pfu_file_t* found_file = NULL;

    when_str_empty(id, exit);
    amxc_llist_for_each(file_it, _files) {
        pfu_file_t* file = amxc_container_of(file_it, pfu_file_t, lit);
        if(file->id != NULL) {
            when_true_status(strcmp(file->id, id) == 0, exit, found_file = file);
        }
    }
exit:
    return found_file;
}

static void get_profile_dm(pfu_profile_t* profile, amxc_var_t* ret) {
    int rv;
    amxc_string_t dotted_path;

    amxc_string_init(&dotted_path, 0);
    when_null(profile, exit);
    when_str_empty(profile->name, exit);
    when_null(ret, exit);
    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Error while fetching %s dm. Has the library been init correctly?", profile->name);
    amxc_string_setf(&dotted_path, "%s.", profile->name);
    rv = amxb_get(get_periodicfileupload_bus(), amxc_string_get(&dotted_path, 0), 3, ret, 1);
    switch(rv) {
    case amxd_status_ok:
        profile->status = (GET_BOOL(amxc_var_get_pathf(ret, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", profile->name), "Enable") ?
                           pfu_profile_status_ok : pfu_profile_status_disabled);
        break;
    case amxd_status_object_not_found:
        profile->status = pfu_profile_status_not_found;
        break;
    default:
        profile->status = pfu_profile_status_unknown;
        SAH_TRACEZ_ERROR(ME, "Unknown error while fetching DM for %s (%d)", amxc_string_get(&dotted_path, 0), rv);
        break;
    }
exit:
    amxc_string_clean(&dotted_path);
    return;
}

static bool pfu_http_response(ftx_request_t* req, void* priv) {
    pfu_profile_t* profile = (pfu_profile_t*) priv;
    pfu_file_t* file = NULL;

    when_null(profile, exit);
    file = profile->parent;
    when_null(file, exit);
    SAH_TRACEZ_NOTICE(ME, "%s upload ended with code %d: %s", file->file_url, ftx_request_get_error_code(req), ftx_request_get_error_reason(req));
    if(file->postupload_cb != NULL) {
        when_failed_trace(file->postupload_cb(file->id, file->postupload_data), exit, ERROR, "Postupload callback failed");
    }
exit:
    return true;
}

static const char* get_amxc_ts_format_string(amxc_ts_t* time) {
    static char format[256] = {0};
    struct tm tm = {0};

    format[0] = '\0';
    when_null(time, exit);
    amxc_ts_to_tm_utc(time, &tm);
    sprintf(format, "%04d-%02d-%02d_%02d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
exit:
    return format;
}

static void pfu_http_request_https(ftx_request_t* req, amxc_var_t* http_dm) {
    int rv = 0;
    amxc_var_t dm;

    amxc_var_init(&dm);
    if(!str_empty(GET_CHAR(http_dm, "CABundle"))) {
        rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(http_dm, "CABundle"), 0, &dm, 1);
        if(rv == amxd_status_ok) {
            ftx_request_set_ca_certificates(req, GETP_CHAR(&dm, "0.0.Certificates"), GETP_CHAR(&dm, "0.0.CADir"));
        } else {
            SAH_TRACEZ_ERROR(ME, "Couldn't get CABundle information for %s (%d)", GET_CHAR(http_dm, "CABundle"), rv);
        }
    }
    if(!str_empty(GET_CHAR(http_dm, "Certificate"))) {
        rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(http_dm, "Certificate"), 0, &dm, 1);
        if(rv == amxd_status_ok) {
            ftx_request_set_client_certificates(req, NULL, GETP_CHAR(&dm, "0.0.ClientCertificate"), GET_CHAR(&dm, "0.0.PrivateKey"));
        } else {
            SAH_TRACEZ_ERROR(ME, "Couldn't get Certificate information for %s (%d)", GET_CHAR(http_dm, "Certificate"), rv);
        }

    }
    amxc_var_clean(&dm);
}

static void pfu_http_request_add_custom_headers(ftx_request_t* req, pfu_profile_t* profile, amxc_var_t* dm) {
    amxc_string_t expected_path;

    amxc_string_init(&expected_path, 0);
    amxc_string_setf(&expected_path, "%s.HTTP.RequestHeaderParameter.", profile->name);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0)) == 0) { // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0), amxc_string_text_length(&expected_path)) == 0) {
            if(str_empty(GET_CHAR(obj, "Name"))) {
                continue;
            }
            if(!str_empty(GET_CHAR(obj, "Value"))) {
                ftx_request_set_http_header(req, GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
            } else if(!str_empty(GET_CHAR(obj, "Reference"))) {
                amxc_var_t ret;
                int rv;

                amxc_var_init(&ret);
                rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(obj, "Reference"), 10, &ret, 1);
                const amxc_htable_t* htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
                if((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL)) {
                    SAH_TRACEZ_ERROR(ME, "Couldn't get the variable value: %s (%d)", GET_CHAR(obj, "Reference"), rv);
                    amxc_var_clean(&ret);
                    continue;
                }
                char* value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
                if(!str_empty(value)) {
                    ftx_request_set_http_header(req, GET_CHAR(obj, "Name"), value);
                }
                free(value);
                amxc_var_clean(&ret);
            }
        }
    }
    amxc_string_clean(&expected_path);
    return;
}

static int pfu_http_forge_request_url(pfu_file_t* file, pfu_profile_t* profile, amxc_var_t* dm, amxc_string_t* url) {
    int rv = -1;
    amxc_ts_t now;
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", profile->name);
    amxc_string_t expected_path;
    uint32_t nb_param = 0;

    amxc_string_init(&expected_path, 0);
    when_null_trace(http_dm, exit, ERROR, "HTTP dm couldn't be found");
    when_str_empty_trace(GET_CHAR(http_dm, "URL"), exit, ERROR, "Profile %s has empty URL.", profile->name);
    amxc_ts_now(&now);
    amxc_string_setf(url, "%s/%s_%s", GET_CHAR(http_dm, "URL"), get_amxc_ts_format_string(&now), basename(file->file_url));
    amxc_string_setf(&expected_path, "%s.HTTP.RequestURIParameter.", profile->name);
    amxc_var_for_each(obj, GETP_ARG(dm, "0.")) {
        if(strcmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0)) == 0) {         // Case for template object
            continue;
        }
        if(strncmp(amxc_var_key(obj), amxc_string_get(&expected_path, 0), amxc_string_text_length(&expected_path)) == 0) {
            if(str_empty(GET_CHAR(obj, "Name"))) {
                continue;
            }
            if(!str_empty(GET_CHAR(obj, "Value"))) {
                if(nb_param == 0) {
                    amxc_string_appendf(url, "?%s=%s", GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
                } else {
                    amxc_string_appendf(url, "&%s=%s", GET_CHAR(obj, "Name"), GET_CHAR(obj, "Value"));
                }
                ++nb_param;
            } else if(!str_empty(GET_CHAR(obj, "Reference"))) {
                amxc_var_t ret;
                int get_rv;

                amxc_var_init(&ret);
                get_rv = amxb_get(get_periodicfileupload_bus(), GET_CHAR(obj, "Reference"), 10, &ret, 1);
                const amxc_htable_t* htable = amxc_var_constcast(amxc_htable_t, GETP_ARG(&ret, "0.0."));
                if((htable == NULL) || (amxc_htable_get_first(htable) == NULL) || (amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit) == NULL)) {
                    SAH_TRACEZ_ERROR(ME, "Couldn't get the variable value: %s (%d)", GET_CHAR(obj, "Reference"), get_rv);
                    amxc_var_clean(&ret);
                    continue;
                }
                char* value = amxc_var_dyncast(cstring_t, amxc_htable_it_get_data(amxc_htable_get_first(htable), amxc_var_t, hit));
                if(!str_empty(value)) {
                    if(nb_param == 0) {
                        amxc_string_appendf(url, "?%s=%s", GET_CHAR(obj, "Name"), value);
                    } else {
                        amxc_string_appendf(url, "&%s=%s", GET_CHAR(obj, "Name"), value);
                    }
                    ++nb_param;
                }
                free(value);
                amxc_var_clean(&ret);
            }
        }
    }
    rv = 0;
exit:
    amxc_string_clean(&expected_path);
    return rv;
}

static void pfu_http_request(pfu_file_t* file, pfu_profile_t* profile, amxc_var_t* dm) {
    amxc_var_t* http_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.HTTP.'.", profile->name);
    amxc_var_t* profile_dm = amxc_var_get_pathf(dm, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.", profile->name);
    ftx_request_t* req = NULL;
    amxc_string_t url;

    amxc_string_init(&url, 0);
    when_false_trace(GET_BOOL(profile_dm, "Enable"), error, WARNING, "Profile is disabled. Not uploading file %s", file->file_url);
    when_failed_trace(ftx_request_new(&req, ftx_request_type_upload, pfu_http_response), error, ERROR, "Couldn't create new HTTP request (libfiletransfer)");
    when_failed_trace(access(file->file_url, F_OK), error, ERROR, "The file to be uploaded doesn't exist %s", file->file_url);
    when_failed_trace(pfu_http_forge_request_url(file, profile, dm, &url), error, ERROR, "Error while trying to forge URL for file: %s", file->id);
    ftx_request_set_url(req, amxc_string_get(&url, 0));
    if(strcmp(GET_CHAR(http_dm, "Method"), "POST") == 0) {
        ftx_request_set_upload_method(req, ftx_upload_method_post);
    } else if(strcmp(GET_CHAR(http_dm, "Method"), "PUT") == 0) {
        ftx_request_set_upload_method(req, ftx_upload_method_put);
    }
    if(!str_empty(GET_CHAR(http_dm, "Username"))) {
        // Not sure if any authentication works
        ftx_request_set_credentials(req, ftx_authentication_any, GET_CHAR(http_dm, "Username"), GET_CHAR(http_dm, "Password"));
    }
    if(strcmp(GET_CHAR(profile_dm, "Protocol"), "HTTPS") == 0) {
        pfu_http_request_https(req, http_dm);
    }
    pfu_http_request_add_custom_headers(req, profile, dm);
    ftx_request_set_ipversion(req, GET_INT32(http_dm, "IPVersion"));
    ftx_request_set_target_file(req, file->file_url);
    ftx_request_set_data(req, profile);
    when_failed_trace(ftx_request_send(req), error, ERROR, "Failed to send the request");
    amxc_string_clean(&url);
    return;
error:
    amxc_string_clean(&url);
    ftx_request_delete(&req);
}

static void pfu_upload_timer_cb(UNUSED amxp_timer_t* timer, void* priv) {
    pfu_profile_t* profile = (pfu_profile_t*) priv;
    pfu_file_t* file = NULL;
    amxc_var_t ret;

    amxc_var_init(&ret);
    when_null(profile, exit);
    file = profile->parent;
    when_null(file, exit);
    switch(file->policy) {
    case pfu_policy_strict:
        get_profile_dm(profile, &ret);
        when_false_trace(profile->status == pfu_profile_status_ok, exit, ERROR, "Profile %s is either disable or unavailable (%d)", profile->name, profile->status);
        if(file->preupload_cb != NULL) {
            periodicfileupload_cb_status_t rv;

            rv = file->preupload_cb(file->id, file->preupload_data);
            if(rv == PFU_CB_DELAY) {
                break;
            }
            when_failed_trace(rv, exit, ERROR, "Preupload callback failed (%d)", rv);
        }
        pfu_http_request(file, profile, &ret);
        break;
    default:
        SAH_TRACEZ_ERROR(ME, "Unknown policy %d", file->policy);
        break;
    }
exit:
    amxc_var_clean(&ret);
    return;
}

static void delete_profile_from_it(amxc_llist_it_t* it) {
    pfu_profile_t* profile = NULL;

    when_null(it, exit);
    profile = amxc_container_of(it, pfu_profile_t, lit);
    when_null(profile, exit);
    free(profile->name);
    profile->name = NULL;
    if(profile->upload_timer != NULL) {
        amxp_timer_delete(&profile->upload_timer);
    }
    profile->parent = NULL;
    free(profile);
exit:
    return;
}

static void delete_file_from_it(amxc_llist_it_t* it) {
    pfu_file_t* file = NULL;

    when_null(it, exit);
    file = amxc_container_of(it, pfu_file_t, lit);
    when_null(file, exit);
    amxc_llist_clean(&file->profiles, delete_profile_from_it);
    free(file->file_url);
    file->file_url = NULL;
    free(file->profile_path);
    file->profile_path = NULL;
    free(file->id);
    file->id = NULL;
    free(file);
exit:
    return;
}

int periodicfileupload_init(amxo_parser_t* parser) {
    int rv = -1;

    when_true_status(_files != NULL, exit, rv = 0);
    when_null_trace(parser, exit, ERROR, "parser argument cannot be NULL");
    _parser = parser;
    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Couldn't find bus for FileTransfer. (is tr181-periodicfileupload running?)");
    when_not_null(_files, exit);
    amxc_llist_new(&_files);
    when_null_trace(_files, exit, ERROR, "Couldn't allocate memory for list");
    rv = ftx_init(connection_cb);
    when_failed_trace(rv, exit, ERROR, "Couldn't initiate libfiletransfer (%d)", rv);
    SAH_TRACEZ_INFO(ME, "Lib periodicfileupload init");
exit:
    return rv;
}

void periodicfileupload_deinit(void) {
    if(_files != NULL) {
        amxc_llist_delete(&_files, delete_file_from_it);
        _parser = NULL;
        ftx_clean();
    }
}

int periodicfileupload_register_file(const char* id, const char* internal_path, const char* profile_path) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_null_trace(get_periodicfileupload_bus(), exit, ERROR, "Couldn't register file. (FileTransfer plugin started?)");
    when_str_empty_trace(id, exit, ERROR, "id (%p) cannot be null or empty", id);
    when_str_empty_trace(internal_path, exit, ERROR, "internal_path (%p) cannot be null or empty", internal_path);
    when_str_empty_trace(profile_path, exit, ERROR, "profile_path (%p) cannot be null or empty", profile_path);
    file = get_file_by_id(id);
    if(file == NULL) {
        file = malloc(sizeof(pfu_file_t));
        when_null_trace(file, exit, ERROR, "Couldn't allocation memory for new file");
        memset(file, 0, sizeof(pfu_file_t));
        amxc_llist_it_init(&file->lit);
        amxc_llist_append(_files, &file->lit);
    }
    file->id = (file->id != NULL) ? file->id : strdup(id);
    if((file->file_url != NULL) && (strcmp(file->file_url, internal_path) != 0)) {
        free(file->file_url);
        file->file_url = NULL;
    }
    file->file_url = (file->file_url != NULL) ? file->file_url : strdup(internal_path);
    if((file->profile_path != NULL) && (strcmp(file->profile_path, internal_path) != 0)) {
        free(file->profile_path);
        file->profile_path = NULL;
    }
    file->profile_path = (file->profile_path != NULL) ? file->profile_path : strdup(profile_path);
    file->interval = DEFAULT_PFU_INTERVAL;
    file->policy = DEFAULT_PFU_POLICY;
    amxc_llist_init(&file->profiles);
    rv = 0;
exit:
    return rv;
}

void periodicfileupload_deregister_file(const char* id) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    amxc_llist_it_take(&file->lit);
    delete_file_from_it(&file->lit);
exit:
    return;
}

int periodicfileupload_set_policy(const char* id, const char* policy) {
    int rv = -1;
    pfu_file_t* file = NULL;
    static const struct {const char* mnemo; pfu_policy_t value;} policy_tab[] = {
        {"Strict", pfu_policy_strict}
    };

    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    when_str_empty_trace(policy, exit, ERROR, "policy argument (%p) cannot be null or empty", policy);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    for(uint32_t i = 0; i < STRUCT_ARRAY_SIZE(policy_tab); ++i) {
        if(strcmp(policy, policy_tab[i].mnemo) == 0) {
            file->policy = policy_tab[i].value;
            rv = 0;
            goto exit;
        }
    }
    SAH_TRACEZ_ERROR(ME, "Unknown policy: %s", policy);
exit:
    return rv;
}

int periodicfileupload_set_interval(const char* id, uint32_t interval) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    when_true_trace(interval == 0, exit, ERROR, "interval argument cannot be 0");
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    file->interval = interval;
    rv = 0;
exit:
    return rv;
}

int periodicfileupload_start(const char* id) {
    int rv = -1;
    pfu_file_t* file = NULL;
    amxc_var_t profiles;
    uint32_t started = 0;

    amxc_var_init(&profiles);
    when_str_empty_trace(id, exit, ERROR, "id argument (%p) cannot be null or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find ID (%s). Has it been registered already?", id);
    when_true_trace(amxc_llist_size(&file->profiles) > 0, exit, ERROR, "id (%s) is already started", id);
    amxc_var_set(csv_string_t, &profiles, file->profile_path);
    when_failed_trace(amxc_var_cast(&profiles, AMXC_VAR_ID_LIST), exit, ERROR, "Profile path is in the wrong format (%s)", file->profile_path);
    for(uint32_t i = 0; i < amxc_llist_size(amxc_var_constcast(amxc_llist_t, &profiles)); ++i) {
        pfu_profile_t* profile = NULL;
        int64_t time_to_next_interval = 0;
        const amxc_ts_t* time_reference = NULL;
        amxc_ts_t now;
        amxc_var_t ret;

        amxc_var_init(&ret);
        profile = calloc(1, sizeof(pfu_profile_t));
        when_null_trace(profile, clean_profile, ERROR, "Couldn't allocate memory for new profile (%s)", GETI_CHAR(&profiles, i));
        amxc_llist_it_init(&profile->lit);
        amxc_llist_append(&file->profiles, &profile->lit);
        profile->name = strdup(GETI_CHAR(&profiles, i));
        profile->parent = file;
        amxp_timer_new(&profile->upload_timer, pfu_upload_timer_cb, profile);
        amxp_timer_set_interval(profile->upload_timer, file->interval * 1000);
        get_profile_dm(profile, &ret);
        when_false_trace(profile->status == pfu_profile_status_ok, clean_profile, WARNING, "Skip this profile %s (%d)", profile->name, profile->status);
        when_null_trace(amxc_var_get_pathf(&ret, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.TimeReference", profile->name), clean_profile, ERROR, "Can't find TimeReference in amxc_var_t");
        time_reference = amxc_var_constcast(amxc_ts_t, amxc_var_get_pathf(&ret, AMXC_VAR_FLAG_DEFAULT, "0.'%s.'.TimeReference", profile->name));
        amxc_ts_now(&now);
        time_to_next_interval = (now.sec - time_reference->sec) % file->interval;
        time_to_next_interval = (time_to_next_interval < 0) ? (time_to_next_interval * -1) : (file->interval - time_to_next_interval) % file->interval;
        amxp_timer_start(profile->upload_timer, time_to_next_interval * 1000);
        ++started;
clean_profile:
        amxc_var_clean(&ret);
    }
    if(started == 0) {
        amxc_llist_clean(&file->profiles, delete_profile_from_it);
        SAH_TRACEZ_ERROR(ME, "None of the profiles are valid");
        goto exit;
    }
    rv = 0;
exit:
    amxc_var_clean(&profiles);
    return rv;
}

int periodicfileupload_stop(const char* id) {
    int rv = -1;
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    when_false_trace(amxc_llist_size(&file->profiles), exit, ERROR, "Cannot stop this file. The file probably wasn't started");
    amxc_llist_clean(&file->profiles, delete_profile_from_it);
    amxc_llist_init(&file->profiles);
    rv = 0;
exit:
    return rv;
}

void periodicfileupload_preupload_cb(const char* id, periodicfileupload_cb_t callback, void* priv) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    file->preupload_cb = callback;
    file->preupload_data = priv;
exit:
    return;
}

void periodicfileupload_postupload_cb(const char* id, periodicfileupload_cb_t callback, void* priv) {
    pfu_file_t* file = NULL;

    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    file->postupload_cb = callback;
    file->postupload_data = priv;
exit:
    return;
}

periodicfileupload_cb_status_t periodicfileupload_exec_script_cb(const char* id, void* priv) {
    periodicfileupload_cb_status_t rv = PFU_CB_ERROR;
    pfu_file_t* file = NULL;
    const char* script = (const char*) priv;
    amxc_string_t script_fullpath;
    char* script_realpath = NULL;
    amxp_subproc_t* proc = NULL;
    const char* scripts_directory = NULL;

    amxc_string_init(&script_fullpath, 0);
    when_str_empty_trace(id, exit, ERROR, "id %p cannot be NULL or empty", id);
    file = get_file_by_id(id);
    when_null_trace(file, exit, ERROR, "Cannot find on going file for id (%s)", id);
    when_str_empty_trace(script, exit, ERROR, "priv cannot be empty");
    scripts_directory = GET_CHAR(amxo_parser_get_config(_parser, "scripts-directory"), NULL);
    amxc_string_setf(&script_fullpath, "%s/%s", scripts_directory, script);
    script_realpath = realpath(amxc_string_get(&script_fullpath, 0), NULL);
    when_str_empty_trace(script_realpath, exit, ERROR, "Couldn't find realpath for %s (%s)", amxc_string_get(&script_fullpath, 0), strerror(errno));
    when_false_trace(strncmp(scripts_directory, script_realpath, strlen(scripts_directory)) == 0, exit, ERROR, "Trying to escape script directory: %s", script_realpath);
    amxp_subproc_new(&proc);
    amxp_subproc_start_wait(proc, 5000, script_realpath, NULL);
    rv = (amxp_subproc_get_exitstatus(proc) == 0) ? PFU_CB_OK : PFU_CB_ERROR;
    if(rv != 0) {
        SAH_TRACEZ_ERROR(ME, "Process %s ended with status %d", script_realpath, rv);
    }
    amxp_subproc_delete(&proc);
exit:
    amxc_string_clean(&script_fullpath);
    free(script_realpath);
    return rv;
}
